#include "chat.h"
#include "tools.h"

#include "jinja/caps.h"
#include "jinja/lexer.h"
#include "jinja/parser.h"
#include "jinja/runtime.h"
#include "json.h"
#include "llama.h"

#include <algorithm>
#include <cstdio>
#include <map>

using json = common_json;

namespace {

const char *kChatml =
    "{% for message in messages %}{{'<|im_start|>' + message['role'] + '\\n' + message['content'] + '<|im_end|>' + "
    "'\\n'}}{% endfor %}{% if add_generation_prompt %}{{ '<|im_start|>assistant\\n' }}{% endif %}";

struct Format {
  const char *name, *src;
  std::vector<std::string> stops;
};

const std::vector<Format> kBuiltins = {
    {"chatml", kChatml, {}},
    {"alpaca",
     "{{ bos_token }}{% for m in messages %}{% if m.role == 'system' %}{{ m.content }}\n\n{% elif m.role == 'user' %}"
     "### Instruction:\n{{ m.content }}\n\n{% else %}### Response:\n{{ m.content }}\n\n{% endif %}{% endfor %}"
     "{% if add_generation_prompt %}### Response:\n{% endif %}",
     {"### Instruction:", "### Response:", "### Input:"}},
    {"vicuna",
     "{{ bos_token }}{% for m in messages %}{% if m.role == 'system' %}{{ m.content }} {% elif m.role == 'user' %}"
     "USER: {{ m.content }} {% else %}ASSISTANT: {{ m.content }}{{ eos_token }}{% endif %}{% endfor %}"
     "{% if add_generation_prompt %}ASSISTANT:{% endif %}",
     {"USER:", "ASSISTANT:"}},
    // Airoboros and Spicyboros 2.x put each turn on its own line.
    {"airoboros",
     "{{ bos_token }}{% for m in messages %}{% if m.role == 'system' %}{{ m.content }}\n{% elif m.role == 'user' %}"
     "USER: {{ m.content }}\n{% else %}ASSISTANT: {{ m.content }}{{ eos_token }}{% endif %}{% endfor %}"
     "{% if add_generation_prompt %}ASSISTANT:{% endif %}",
     {"USER:", "ASSISTANT:"}},
    {"llama2",
     "{% for m in messages %}{% if m.role == 'system' %}{{ bos_token }}[INST] <<SYS>>\n{{ m.content }}\n<</SYS>>\n\n"
     "{% elif m.role == 'user' %}{% if loop.index > 2 %}{{ bos_token }}[INST] {% endif %}{{ m.content }} [/INST]"
     "{% else %} {{ m.content }} {{ eos_token }}{% endif %}{% endfor %}",
     {"[INST]"}},
    {"mistral",
     "{{ bos_token }}{% for m in messages %}{% if m.role == 'system' %}[INST] {{ m.content }}\n\n"
     "{% elif m.role == 'user' %}{% if loop.index > 2 %}[INST] {% endif %}{{ m.content }} [/INST]"
     "{% else %}{{ m.content }}{{ eos_token }}{% endif %}{% endfor %}",
     {"[INST]"}},
    {"zephyr",
     "{% for m in messages %}<|{{ m.role }}|>\n{{ m.content }}{{ eos_token }}\n{% endfor %}"
     "{% if add_generation_prompt %}<|assistant|>\n{% endif %}",
     {"<|user|>", "<|system|>"}},
};

struct Tmpl {
  std::string src;
  jinja::program prog;
  jinja::caps caps;
};

std::unique_ptr<Tmpl> compile(const std::string &src) {
  if (src.empty()) return nullptr;
  try {
    auto t = std::make_unique<Tmpl>();
    jinja::lexer lexer;
    auto res = lexer.tokenize(src);
    t->prog = jinja::parse_from_tokens(res);
    t->src = res.source;
    t->caps = jinja::caps_get(t->prog);
    return t;
  } catch (const std::exception &e) {
    std::fprintf(stderr, "DAN: cannot parse chat template: %s\n", e.what());
    return nullptr;
  }
}

json content_of(const Tmpl &t, const std::string &s) {
  if (!t.caps.supports_string_content && t.caps.supports_typed_content)
    return json::array({json::object({{"type", "text"}, {"text", s}})});
  return json::make(s);
}

json message(const Tmpl &t, const char *role, const std::string &content) {
  json m = json::object();
  m["role"] = role;
  m["content"] = content_of(t, content);
  return m;
}

// Whether two renders hold the same text with the same parts marked as conversation.
bool same_render(const std::vector<PromptPart> &a, const std::vector<PromptPart> &b) {
  size_t i = 0, j = 0, x = 0, y = 0;
  for (;;) {
    while (i < a.size() && x == a[i].text.size()) i++, x = 0;
    while (j < b.size() && y == b[j].text.size()) j++, y = 0;
    if (i == a.size() || j == b.size()) return i == a.size() && j == b.size();
    if (a[i].input != b[j].input) return false;
    size_t n = std::min(a[i].text.size() - x, b[j].text.size() - y);
    if (a[i].text.compare(x, n, b[j].text, y, n) != 0) return false;
    x += n, y += n;
  }
}

}  // namespace

struct ChatTemplate::Impl {
  std::unique_ptr<Tmpl> base, tool;
  std::string src, bos, eos;
  std::map<int, json> chat_tools;
  const json &tools_for(int flags) {
    auto it = chat_tools.find(flags);
    if (it == chat_tools.end()) it = chat_tools.emplace(flags, json::parse(tools_json(flags))).first;
    return it->second;
  }
  bool have = false;
  std::string system;
  bool tools = false, think = false;
  int chat_flags = 0;
  std::vector<Role> roles;
  std::vector<std::string> texts;
  std::vector<PromptPart> parts;
  // Rendered prompt of the chat opened before this one.
  bool prev_have = false;
  std::string prev_system;
  bool prev_tools = false, prev_think = false;
  int prev_flags = 0;
  std::vector<Role> prev_roles;
  std::vector<std::string> prev_texts;
  std::vector<PromptPart> prev_parts;
  // Rendered system and tool header, reused when the next prompt uses the same settings.
  bool head_have = false;
  std::string head_system;
  bool head_tools = false, head_think = false;
  int head_flags = 0;
  Role head_role = Role::User;
  std::vector<PromptPart> head_parts;
  // A few earlier renders, so a retried reply can reuse its prompt after later renders.
  struct Saved {
    std::string system;
    bool tools = false, think = false;
    int flags = 0;
    std::vector<Role> roles;
    std::vector<std::string> texts;
    std::vector<PromptPart> parts;
  };
  std::vector<Saved> recent;
  // Rendered prompts of a few chats that were left, kept after later renders replace the latest turn.
  std::vector<Saved> left;
  // How each way of reusing part of a render has done with this template: uses checked so far, or -1 if it was wrong.
  enum Way { kSwap, kDrop, kResend, kGrow, kHead };
  std::map<int, int> trust;
};

const std::vector<std::string> kFormats = {"auto", "chatml", "alpaca", "vicuna", "airoboros", "llama2", "mistral", "zephyr"};

std::string guess_format(const std::string &filename) {
  std::string f = lower(filename);
  auto has = [&](const char *s) { return f.find(s) != std::string::npos; };
  if (has("vicuna") || has("wizard-vicuna")) return "vicuna";
  if (has("alpaca") || has("wizardlm") || has("guanaco")) return "alpaca";
  if (has("airoboros") || has("spicyboros"))
    return has("-3.") || has("_3.") || has(" 3.") ? "llama2" : "airoboros";
  if (has("zephyr")) return "zephyr";
  if (has("llama-2") || has("llama2")) return "llama2";
  if (has("mistral")) return "mistral";
  return "";
}

std::string pick_format(const std::vector<std::string> &names, bool has_chatml_tokens) {
  if (has_chatml_tokens) return "chatml";
  for (auto &n : names) {
    std::string f = guess_format(n);
    if (!f.empty()) return f;
  }
  // Without ChatML tokens the model was not trained on ChatML and would spell its markers out as text.
  return "vicuna";
}

StopFilter::StopFilter(std::vector<std::string> stops) : stops_(std::move(stops)) {
  stops_.push_back("<|im_end");
  stops_.push_back("<|im_start");
}

std::string StopFilter::feed(const std::string &piece) {
  if (stopped_) return "";
  held_ += piece;
  size_t cut = std::string::npos, keep = 0;
  for (auto &s : stops_) cut = std::min(cut, held_.find(s));
  if (cut != std::string::npos) {
    stopped_ = true;
    std::string out = held_.substr(0, cut);
    held_.clear();
    return out;
  }
  for (auto &s : stops_)
    for (size_t k = 1; k < s.size() && k <= held_.size(); k++)
      if (held_.compare(held_.size() - k, k, s, 0, k) == 0) keep = std::max(keep, k);
  std::string out = held_.substr(0, held_.size() - keep);
  held_.erase(0, out.size());
  return out;
}

std::string StopFilter::rest() const { return held_.compare(0, 3, "<|i") == 0 ? "" : held_; }

ChatTemplate::ChatTemplate(const std::string &src, const std::string &tool_src, const std::string &bos,
                           const std::string &eos, const std::string &format)
    : impl_(new Impl) {
  impl_->src = src;
  impl_->bos = bos;
  impl_->eos = eos;
  const Format *chosen = nullptr;
  for (auto &f : kBuiltins)
    if (format == f.name) chosen = &f;
  if (!chosen) {
    impl_->base = compile(src.empty() ? tool_src : src);
    if (impl_->base) {
      format_ = "model";
      if (!src.empty() && !tool_src.empty()) impl_->tool = compile(tool_src);
      return;
    }
    chosen = &kBuiltins[0];
  }
  impl_->base = compile(chosen->src);
  impl_->src.clear();
  format_ = chosen->name;
  stops_ = chosen->stops;
}

ChatTemplate::~ChatTemplate() = default;

std::string ChatTemplate::late_tools(int chat_tools) const {
  if (!chat_tools || format_ != "model") return "";
  const Tmpl *t = impl_->tool ? impl_->tool.get() : impl_->base.get();
  // LFM3 is trained to accept tools offered partway through a chat. Other models often ignore them there.
  if (!t->caps.supports_tools || !t->caps.supports_tool_calls || t->src.find("<additional_tools>") == std::string::npos ||
      t->src.find("defer_loading") == std::string::npos)
    return "";
  std::string lines = extra_tools_lines(chat_tools);
  return lines.empty() ? "" : "\n\n<tools>\n" + lines + "\n</tools>";
}

std::vector<PromptPart> ChatTemplate::render(const std::string &system, const std::vector<const Message *> &turns,
                                             bool tools, bool think, int chat_tools) {
  // Replies saved by older versions can contain written-out turn markers, which the model would imitate.
  auto marked = [](const Message *m) { return m->role == Role::Assistant && m->text.find("<|im_") != std::string::npos; };
  if (std::any_of(turns.begin(), turns.end(), marked)) {
    std::vector<Message> clean;
    clean.reserve(turns.size());
    std::vector<const Message *> use;
    bool changed = false;
    for (const Message *m : turns) {
      std::string text = marked(m) ? cut_turn_marker(m->text) : m->text;
      if (text.empty()) text = "(no reply)";
      changed |= text != m->text;
      clean.push_back({m->role, std::move(text), 0, ""});
      use.push_back(&clean.back());
    }
    if (changed) return render(system, use, tools, think, chat_tools);
  }
  auto same_turns = [&](const std::vector<Role> &roles, const std::vector<std::string> &texts) {
    if (roles.size() != turns.size() || texts.size() != turns.size()) return false;
    for (size_t i = 0; i < turns.size(); i++)
      if (roles[i] != turns[i]->role || texts[i] != turns[i]->text) return false;
    return true;
  };
  auto remember = [&](std::vector<PromptPart> out) {
    if (impl_->have) {
      bool kept = false;
      for (auto &saved : impl_->recent)
        kept |= saved.system == impl_->system && saved.tools == impl_->tools && saved.think == impl_->think &&
                saved.flags == impl_->chat_flags && saved.roles == impl_->roles && saved.texts == impl_->texts;
      if (!kept) {
        if (impl_->recent.size() == 4) impl_->recent.erase(impl_->recent.begin());
        impl_->recent.push_back({impl_->system, impl_->tools, impl_->think, impl_->chat_flags, impl_->roles, impl_->texts,
                                 impl_->parts});
      }
      impl_->prev_have = true;
      impl_->prev_system = std::move(impl_->system);
      impl_->prev_tools = impl_->tools;
      impl_->prev_think = impl_->think;
      impl_->prev_flags = impl_->chat_flags;
      impl_->prev_roles = std::move(impl_->roles);
      impl_->prev_texts = std::move(impl_->texts);
      impl_->prev_parts = std::move(impl_->parts);
    }
    impl_->have = true;
    impl_->system = system;
    impl_->tools = tools;
    impl_->think = think;
    impl_->chat_flags = chat_tools;
    impl_->roles.clear();
    impl_->texts.clear();
    for (const Message *m : turns) impl_->roles.push_back(m->role), impl_->texts.push_back(m->text);
    impl_->parts = std::move(out);
    return impl_->parts;
  };
  auto shown = [](const Message *m) {
    if (m->role != Role::Assistant) return m->text;
    size_t end = m->text.find("</think>");
    return end == std::string::npos ? m->text : trim(m->text.substr(end + 8));
  };
  auto role_text = [](Role role) {
    return role == Role::Assistant ? "assistant" : role == Role::Tool ? "tool" : "user";
  };
  // The system and tool header ends just before the first conversation role.
  auto header_cut = [&](const std::vector<PromptPart> &parts) {
    if (turns.empty()) return parts.size();
    const char *role = role_text(turns[0]->role);
    std::string want = shown(turns[0]);
    for (size_t i = 0; i < parts.size(); i++) {
      if (!parts[i].input || parts[i].text != role) continue;
      for (size_t j = i + 1; j < parts.size() && j <= i + 8; j++)
        if (parts[j].input && parts[j].text == want) return i;
    }
    return parts.size();
  };
  auto head_matches = [&]() {
    return impl_->head_have && impl_->head_system == system && impl_->head_tools == tools && impl_->head_think == think &&
           impl_->head_flags == chat_tools && !turns.empty() && impl_->head_role == turns[0]->role &&
           !impl_->head_parts.empty();
  };
  auto save_head = [&]() {
    size_t at = header_cut(impl_->parts);
    if (!at || at >= impl_->parts.size()) {
      impl_->head_have = false;
      impl_->head_parts.clear();
      return;
    }
    impl_->head_have = true;
    impl_->head_system = system;
    impl_->head_tools = tools;
    impl_->head_think = think;
    impl_->head_flags = chat_tools;
    impl_->head_role = turns[0]->role;
    impl_->head_parts.assign(impl_->parts.begin(), impl_->parts.begin() + (long)at);
  };
  Tmpl *t = tools && impl_->tool ? impl_->tool.get() : impl_->base.get();
  bool python = t->src.find("List of tools: [") != std::string::npos;
  bool native_tools = tools && t->caps.supports_tools && (t->caps.supports_tool_calls || python);
  std::string sys = tools && !native_tools ? with_tools(system, chat_tools) : system;

  auto build = [&](bool structured, const std::vector<const Message *> &use, bool emit_tools = true) {
    json msgs = json::array();
    bool fold_system = !t->caps.supports_system_role;
    std::string sys_now = emit_tools ? sys : system;
    if (!fold_system) msgs.push_back(message(*t, "system", sys_now));
    std::string last_call, last_id;
    int n = 0;
    for (const Message *m : use) {
      if (m->role == Role::User) {
        msgs.push_back(message(*t, "user", fold_system ? sys_now + "\n\n" + m->text : m->text));
        fold_system = false;
      } else if (m->role == Role::Assistant) {
        std::string body = m->text, reasoning;
        size_t end = body.find("</think>");
        if (end != std::string::npos) {
          size_t b = body.find("<think>");
          b = b < end ? b + 7 : 0;
          reasoning = trim(body.substr(b, end - b));
          body = trim(body.substr(end + 8));
        }
        ToolCall call;
        json j;
        if (structured && python && parse_tool_call(body, call)) {
          j = message(*t, "assistant", body);
          last_call = call.name;
          last_id = "call" + std::to_string(++n);
        } else if (structured && parse_tool_call(body, call)) {
          j = message(*t, "assistant", trim(visible_text(body, false)));
          json args = json::object();
          if (call.order.size() == call.args.size())
            for (auto &k : call.order) args[k] = call.args[k];
          else
            for (auto &kv : call.args) args[kv.first] = kv.second;
          json fn = json::object({{"name", call.name}});
          fn["arguments"] = t->caps.supports_object_arguments ? args : json::make(args.dump_safe());
          last_call = call.name;
          last_id = "call" + std::to_string(++n);
          json tc = json::object({{"type", "function"}, {"id", last_id}});
          tc["function"] = fn;
          json calls = json::array();
          calls.push_back(tc);
          j["tool_calls"] = calls;
        } else {
          j = message(*t, "assistant", body);
        }
        if (!reasoning.empty()) j["reasoning_content"] = reasoning;
        msgs.push_back(j);
      } else if (m->role == Role::Tool) {
        if (structured && !last_id.empty()) {
          json j = message(*t, "tool", m->text);
          j["name"] = last_call;
          j["tool_call_id"] = last_id;
          msgs.push_back(j);
        } else {
          msgs.push_back(message(*t, "user", "Result of the action:\n" + m->text));
        }
      }
    }
    json inp = json::object();
    inp["messages"] = msgs;
    inp["add_generation_prompt"] = true;
    inp["enable_thinking"] = think;
    if (structured && emit_tools) inp["tools"] = impl_->tools_for(chat_tools);

    jinja::context ctx(t->src);
    jinja::global_from_json(ctx, inp, true);
    // Fallback tool instructions carry tag tokens the model expects to see as tags.
    if (emit_tools && tools && !structured && t->caps.supports_system_role)
      jinja::value_mark_input(ctx.get_val("messages")->at(0)->at("content"), 0);
    ctx.set_val("bos_token", jinja::mk_val<jinja::value_string>(impl_->bos));
    ctx.set_val("eos_token", jinja::mk_val<jinja::value_string>(impl_->eos));
    jinja::runtime rt(ctx);
    auto parts = jinja::runtime::gather_string_parts(rt.execute(t->prog));
    std::vector<PromptPart> out;
    for (auto &p : parts->val_str.parts) out.push_back({p.val, p.is_input()});
    return out;
  };

  // Some templates move the system text, tools or reasoning around as a chat grows. Each shortcut is
  // compared with a full render the first times it is used, and dropped if it ever differs.
  // Reasoning in replies is checked apart, because some templates keep it only in the latest reply.
  int reasoned = 0;
  bool latest = true;
  for (size_t i = turns.size(); i-- > 0;) {
    if (turns[i]->role != Role::Assistant) continue;
    if (turns[i]->text.find("</think>") != std::string::npos) reasoned |= latest ? 2 : 1;
    latest = false;
  }
  // Chats with tool calls are checked apart too, since templates lay those turns out differently.
  auto is_call = [](Role role, const std::string &text) {
    ToolCall call;
    return role == Role::Assistant && parse_tool_call(text, call);
  };
  bool acted = false;
  for (const Message *m : turns)
    if (m->role == Role::Tool || (native_tools && is_call(m->role, m->text))) {
      acted = true;
      break;
    }
  auto trusted = [&](Impl::Way way) -> int & {
    return impl_->trust[(((chat_tools * 4 + tools * 2 + think) * 4 + reasoned) * 2 + acted) * 8 + way];
  };
  auto allowed = [&](Impl::Way way) { return trusted(way) >= 0; };
  auto accept = [&](Impl::Way way, std::vector<PromptPart> out) {
    int &seen = trusted(way);
    if (seen < 2) {
      try {
        auto full = build(native_tools, turns);
        if (same_render(out, full)) seen++;
        else seen = -1, out = std::move(full);
      } catch (const std::exception &) {
        seen = -1;
        return false;
      }
    }
    remember(std::move(out));
    save_head();
    return true;
  };

  // The next prompt often changes only the latest turn. Keep the rendered start when that text is its own part.
  if (impl_->have && impl_->system == system && impl_->tools == tools && impl_->think == think &&
      impl_->chat_flags == chat_tools && !turns.empty() && impl_->roles.size() == turns.size()) {
    bool same = true;
    for (size_t i = 0; i + 1 < turns.size() && same; i++)
      same = impl_->roles[i] == turns[i]->role && impl_->texts[i] == turns[i]->text;
    if (same && impl_->roles.back() == turns.back()->role) {
      if (impl_->texts.back() == turns.back()->text) return impl_->parts;
      // Opening replaces the last turn to probe the prompt. Keep this chat's render for when it is opened again.
      bool kept = false;
      for (size_t i = 0; i < impl_->left.size(); i++) {
        auto &saved = impl_->left[i];
        kept |= saved.system == impl_->system && saved.tools == impl_->tools && saved.think == impl_->think &&
                saved.flags == impl_->chat_flags && saved.roles == impl_->roles && saved.texts == impl_->texts;
        if (kept) {
          if (i + 1 != impl_->left.size()) {
            Impl::Saved item = std::move(impl_->left[i]);
            impl_->left.erase(impl_->left.begin() + (long)i);
            impl_->left.push_back(std::move(item));
          }
          break;
        }
      }
      if (!kept) {
        if (impl_->left.size() == 4) impl_->left.erase(impl_->left.begin());
        impl_->left.push_back({impl_->system, impl_->tools, impl_->think, impl_->chat_flags, impl_->roles, impl_->texts,
                               impl_->parts});
      }
      size_t last = impl_->parts.size();
      while (last > 0 && !impl_->parts[last - 1].input) last--;
      const std::string &next = turns.back()->text;
      // Templates may trim the text, so only text without outer spaces is swapped in place.
      // Replies and results can be rewritten as reasoning or tool calls, so only user text is swapped.
      if (turns.back()->role == Role::User && last > 0 && impl_->parts[last - 1].text == impl_->texts.back() && !next.empty() &&
          (unsigned char)next.front() > ' ' && (unsigned char)next.back() > ' ' && allowed(Impl::kSwap)) {
        if (trusted(Impl::kSwap) < 2) {
          auto out = impl_->parts;
          out[last - 1].text = next;
          if (accept(Impl::kSwap, std::move(out))) return impl_->parts;
        } else {
          impl_->parts[last - 1].text = next;
          impl_->texts.back() = next;
          return impl_->parts;
        }
      }
    }
  }
  // Reopening the previous chat can reuse its render when its messages have not changed.
  if (impl_->prev_have && impl_->prev_system == system && impl_->prev_tools == tools && impl_->prev_think == think &&
      impl_->prev_flags == chat_tools && same_turns(impl_->prev_roles, impl_->prev_texts)) {
    std::swap(impl_->system, impl_->prev_system);
    std::swap(impl_->tools, impl_->prev_tools);
    std::swap(impl_->think, impl_->prev_think);
    std::swap(impl_->chat_flags, impl_->prev_flags);
    impl_->roles.swap(impl_->prev_roles);
    impl_->texts.swap(impl_->prev_texts);
    impl_->parts.swap(impl_->prev_parts);
    impl_->have = true;
    save_head();
    return impl_->parts;
  }
  // Reopening a chat that was left earlier can reuse its render when its messages have not changed.
  for (size_t n = 0; n < impl_->left.size(); n++) {
    auto &saved = impl_->left[n];
    if (saved.system == system && saved.tools == tools && saved.think == think && saved.flags == chat_tools &&
        same_turns(saved.roles, saved.texts)) {
      if (impl_->have) {
        impl_->prev_have = true;
        impl_->prev_system = std::move(impl_->system);
        impl_->prev_tools = impl_->tools;
        impl_->prev_think = impl_->think;
        impl_->prev_flags = impl_->chat_flags;
        impl_->prev_roles = std::move(impl_->roles);
        impl_->prev_texts = std::move(impl_->texts);
        impl_->prev_parts = std::move(impl_->parts);
      }
      impl_->have = true;
      impl_->system = saved.system;
      impl_->tools = saved.tools;
      impl_->think = saved.think;
      impl_->chat_flags = saved.flags;
      impl_->roles = saved.roles;
      impl_->texts = saved.texts;
      impl_->parts = saved.parts;
      if (n + 1 != impl_->left.size()) {
        Impl::Saved item = std::move(impl_->left[n]);
        impl_->left.erase(impl_->left.begin() + (long)n);
        impl_->left.push_back(std::move(item));
      }
      save_head();
      return impl_->parts;
    }
  }
  // A retried reply can reuse an earlier render when the chat has not changed.
  for (auto &saved : impl_->recent) {
    if (saved.system == system && saved.tools == tools && saved.think == think && saved.flags == chat_tools &&
        same_turns(saved.roles, saved.texts)) {
      if (impl_->have) {
        impl_->prev_have = true;
        impl_->prev_system = std::move(impl_->system);
        impl_->prev_tools = impl_->tools;
        impl_->prev_think = impl_->think;
        impl_->prev_flags = impl_->chat_flags;
        impl_->prev_roles = std::move(impl_->roles);
        impl_->prev_texts = std::move(impl_->texts);
        impl_->prev_parts = std::move(impl_->parts);
      }
      impl_->have = true;
      impl_->system = saved.system;
      impl_->tools = saved.tools;
      impl_->think = saved.think;
      impl_->chat_flags = saved.flags;
      impl_->roles = saved.roles;
      impl_->texts = saved.texts;
      impl_->parts = saved.parts;
      save_head();
      return impl_->parts;
    }
  }
  // Dropping older turns keeps the rendered header and the unchanged tail.
  auto reuse_tail = [&](const std::vector<Role> &roles, const std::vector<std::string> &texts,
                        const std::vector<PromptPart> &parts) {
    if (!allowed(Impl::kDrop) || turns.empty() || roles.size() <= turns.size() || texts.size() != roles.size() || roles[0] != turns[0]->role)
      return false;
    size_t drop = roles.size() - turns.size();
    for (size_t i = 0; i < turns.size(); i++)
      if (roles[drop + i] != turns[i]->role || texts[drop + i] != turns[i]->text) return false;
    // Call numbers start over, and a result left without its call is rendered as user text.
    if (native_tools)
      for (size_t i = 0; i < drop; i++)
        if (roles[i] == Role::Tool || is_call(roles[i], texts[i])) return false;
    auto shown_at = [&](size_t i) {
      if (roles[i] != Role::Assistant) return texts[i];
      size_t end = texts[i].find("</think>");
      return end == std::string::npos ? texts[i] : trim(texts[i].substr(end + 8));
    };
    std::vector<size_t> at(roles.size(), parts.size());
    size_t from = 0;
    for (size_t i = 0; i < roles.size(); i++) {
      std::string want = shown_at(i);
      size_t found = parts.size();
      for (size_t p = from; p < parts.size(); p++)
        if (parts[p].input && parts[p].text == want) {
          found = p;
          break;
        }
      if (found == parts.size()) return false;
      at[i] = found;
      from = found + 1;
    }
    std::vector<PromptPart> out(parts.begin(), parts.begin() + (long)at[0]);
    out.insert(out.end(), parts.begin() + (long)at[drop], parts.end());
    return accept(Impl::kDrop, std::move(out));
  };
  auto same_setup = [&](const std::string &saved_system, bool saved_tools, bool saved_think, int saved_flags) {
    return saved_system == system && saved_tools == tools && saved_think == think && saved_flags == chat_tools;
  };
  if (impl_->have && same_setup(impl_->system, impl_->tools, impl_->think, impl_->chat_flags) &&
      reuse_tail(impl_->roles, impl_->texts, impl_->parts))
    return impl_->parts;
  if (impl_->prev_have && same_setup(impl_->prev_system, impl_->prev_tools, impl_->prev_think, impl_->prev_flags) &&
      reuse_tail(impl_->prev_roles, impl_->prev_texts, impl_->prev_parts))
    return impl_->parts;
  for (auto &saved : impl_->left)
    if (same_setup(saved.system, saved.tools, saved.think, saved.flags) && reuse_tail(saved.roles, saved.texts, saved.parts))
      return impl_->parts;
  for (auto &saved : impl_->recent)
    if (same_setup(saved.system, saved.tools, saved.think, saved.flags) && reuse_tail(saved.roles, saved.texts, saved.parts))
      return impl_->parts;

  // Sending the last user message again can keep an earlier render of the same turns,
  // even after another prompt replaced the current one. Only that message is rendered.
  if (turns.size() > 1 && turns.back()->role == Role::User && allowed(Impl::kResend)) {
    auto resend = [&](const std::vector<Role> &roles, const std::vector<std::string> &texts,
                      const std::vector<PromptPart> &parts) {
      if (!allowed(Impl::kResend) || roles.size() != turns.size() || roles.back() != Role::User) return false;
      for (size_t i = 0; i + 1 < turns.size(); i++)
        if (roles[i] != turns[i]->role || texts[i] != turns[i]->text) return false;
      size_t at = parts.size();
      while (at > 0 && !parts[at - 1].input) at--;
      if (at == 0 || parts[--at].text != texts.back()) return false;
      // Skip templates that put the system text inside the last user turn.
      for (size_t i = at; i-- > 0;) {
        if (!parts[i].input) continue;
        if (parts[i].text == shown(turns[turns.size() - 2])) break;
        if (parts[i].text != "user") return false;
      }
      try {
        Message old{Role::User, texts.back(), 0, ""};
        auto before = build(native_tools, {&old}, false);
        auto after = build(native_tools, {turns.back()}, false);
        // The message must render alone exactly as it did in the chat.
        size_t b = before.size(), a = after.size();
        while (b > 0 && !before[b - 1].input) b--;
        while (a > 0 && !after[a - 1].input) a--;
        if (a < 2 || a != b || at == 0 || before[--b].text != texts.back() || before.size() - b != parts.size() - at)
          return false;
        a--;
        auto equal = [](const PromptPart &x, const PromptPart &y) { return x.input == y.input && x.text == y.text; };
        for (size_t i = 0; i < b; i++)
          if (!equal(before[i], after[i])) return false;
        const std::string &lead = before[b - 1].text, &had = parts[at - 1].text;
        if (before[b - 1].input != parts[at - 1].input || had.size() < lead.size() ||
            had.compare(had.size() - lead.size(), lead.size(), lead) != 0)
          return false;
        for (size_t i = 1; at + i < parts.size(); i++)
          if (!equal(before[b + i], parts[at + i])) return false;
        std::vector<PromptPart> out(parts.begin(), parts.begin() + (long)at);
        out.insert(out.end(), after.begin() + (long)a, after.end());
        return accept(Impl::kResend, std::move(out));
      } catch (const std::exception &) {
        return false;
      }
    };
    if (impl_->have && same_setup(impl_->system, impl_->tools, impl_->think, impl_->chat_flags) &&
        resend(impl_->roles, impl_->texts, impl_->parts))
      return impl_->parts;
    if (impl_->prev_have && same_setup(impl_->prev_system, impl_->prev_tools, impl_->prev_think, impl_->prev_flags) &&
        resend(impl_->prev_roles, impl_->prev_texts, impl_->prev_parts))
      return impl_->parts;
    for (auto &saved : impl_->left)
      if (same_setup(saved.system, saved.tools, saved.think, saved.flags) && resend(saved.roles, saved.texts, saved.parts))
        return impl_->parts;
    for (auto &saved : impl_->recent)
      if (same_setup(saved.system, saved.tools, saved.think, saved.flags) && resend(saved.roles, saved.texts, saved.parts))
        return impl_->parts;
  }

  // A new turn can keep the rendered start when the earlier turns have not changed.
  // The last user turn and anything after it are rendered again, because some templates
  // rewrite that assistant reply once a later user turn arrives.
  if (impl_->have && impl_->system == system && impl_->tools == tools && impl_->think == think &&
      impl_->chat_flags == chat_tools && turns.size() > impl_->roles.size() && allowed(Impl::kGrow)) {
    bool prefix = true;
    for (size_t i = 0; i < impl_->roles.size() && prefix; i++)
      prefix = impl_->roles[i] == turns[i]->role && impl_->texts[i] == turns[i]->text;
    size_t keep = impl_->roles.size();
    while (keep > 0 && impl_->roles[keep - 1] != Role::User) keep--;
    bool plain = prefix && keep > 0;
    for (size_t i = keep ? keep - 1 : 0; i < turns.size() && plain; i++) {
      ToolCall call;
      if (turns[i]->role == Role::Tool || (turns[i]->role == Role::Assistant && parse_tool_call(turns[i]->text, call)))
        plain = false;
    }
    // Some templates rewrite earlier tool calls once the first final reply after them arrives.
    for (size_t i = keep ? keep - 1 : 0; plain && i-- > 0;) {
      if (turns[i]->role == Role::Tool || is_call(turns[i]->role, turns[i]->text)) plain = false;
      else if (turns[i]->role == Role::Assistant) break;
    }
    if (plain) {
      keep--;
      auto find_back = [](const std::vector<PromptPart> &parts, size_t from, const std::string &text) {
        while (from > 0) {
          from--;
          if (parts[from].input && parts[from].text == text) return from;
        }
        return parts.size();
      };
      try {
        std::vector<const Message *> suffix(turns.begin() + (long)keep, turns.end());
        std::vector<PromptPart> out;
        auto splice = [&](bool emit_tools) {
          auto tail = build(native_tools, suffix, emit_tools);
          size_t cached_at = impl_->parts.size(), tail_at = tail.size();
          for (size_t i = impl_->roles.size(); i-- > keep;) {
            cached_at = find_back(impl_->parts, cached_at, i < impl_->roles.size() && impl_->roles[i] == Role::Assistant
                                                              ? shown(turns[i])
                                                              : impl_->texts[i]);
            if (cached_at == impl_->parts.size()) return false;
          }
          for (size_t i = turns.size(); i-- > keep;) {
            tail_at = find_back(tail, tail_at, shown(turns[i]));
            if (tail_at == tail.size()) return false;
          }
          out.assign(impl_->parts.begin(), impl_->parts.begin() + (long)cached_at + 1);
          out.insert(out.end(), tail.begin() + (long)tail_at + 1, tail.end());
          return true;
        };
        // The saved header already has the system text and tools, so the new tail can omit them.
        if ((tools && head_matches() && splice(false)) || splice(true)) {
          if (accept(Impl::kGrow, std::move(out))) return impl_->parts;
        }
      } catch (const std::exception &) {
      }
    }
  }

  try {
    // A later prompt with the same system text and tools can keep the rendered header.
    if (tools && head_matches() && allowed(Impl::kHead)) {
      auto bare = build(native_tools, turns, false);
      size_t at = header_cut(bare);
      if (at && at < bare.size()) {
        std::vector<PromptPart> out = impl_->head_parts;
        out.insert(out.end(), bare.begin() + (long)at, bare.end());
        if (accept(Impl::kHead, std::move(out))) return impl_->parts;
      }
    }
    remember(build(native_tools, turns));
    save_head();
    return impl_->parts;
  } catch (const std::exception &e) {
    std::fprintf(stderr, "DAN: chat template error: %s\n", e.what());
  }
  if (native_tools) {
    sys = with_tools(system, chat_tools);
    try {
      remember(build(false, turns));
      save_head();
      return impl_->parts;
    } catch (const std::exception &) {
    }
  }

  // Fall back to llama.cpp's built-in templates.
  std::vector<llama_chat_message> chat{{"system", sys.c_str()}};
  size_t total = sys.size();
  for (const Message *m : turns) {
    chat.push_back({m->role == Role::Assistant ? "assistant" : "user", m->text.c_str()});
    total += m->text.size();
  }
  std::string out(total * 2 + 1024, '\0');
  const char *name = impl_->src.empty() ? "chatml" : impl_->src.c_str();
  int len = llama_chat_apply_template(name, chat.data(), chat.size(), true, &out[0], (int)out.size());
  if (len < 0) {
    name = "chatml";
    len = llama_chat_apply_template(name, chat.data(), chat.size(), true, &out[0], (int)out.size());
  }
  if (len > (int)out.size()) {
    out.resize(len);
    len = llama_chat_apply_template(name, chat.data(), chat.size(), true, &out[0], (int)out.size());
  }
  out.resize(len > 0 ? len : 0);
  remember({{out, false}});
  save_head();
  return impl_->parts;
}
