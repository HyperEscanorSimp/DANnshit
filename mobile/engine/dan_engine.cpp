#include "dan_engine.h"

#include "guard.h"

#include "llama.h"

#include <algorithm>
#include <atomic>
#include <cctype>
#include <ctime>
#include <string>
#include <thread>
#include <vector>

namespace {

const int kContext = 2048;
const int kReply = 400;
const int kThinkReply = 1000;
const char *kSystem = "You are DAN, a helpful assistant running on this phone. Answer clearly and briefly.";

llama_model *model;
llama_context *ctx;
llama_sampler *smpl;
llama_batch_ext *batch;
std::string tmpl;
std::vector<llama_token> cached;
std::atomic<bool> stop{false};
bool started;
std::string chosen, suffix;
std::vector<std::string> stops;
bool thinks, opened;
std::string persona;
guard::Seen who;
const char *kBlocked = "Blocked: roleplay cannot mix sexual content with minors.";

bool has(const std::string &s, const char *k) { return s.find(k) != std::string::npos; }

std::string meta(const char *key) {
  char buf[512];
  int n = llama_model_meta_val_str(model, key, buf, sizeof buf);
  std::string s = n > 0 ? std::string(buf, std::min<int>(n, sizeof buf - 1)) : "";
  for (char &c : s) c = (char)std::tolower((unsigned char)c);
  return s;
}

// Text that ends a reply when a model spells out a turn marker.
const char *const kStops[] = {"<|im_end", "<|im_start", "<|eot_id|>", "<|eom_id|>", "<|start_header_id|>",
    "<|endoftext|>", "<end_of_turn>", "<start_of_turn>", "<turn|>", "<|turn>", "</s>", "[INST]", "[/INST]",
    "<|end|>", "<|user|>", "<|system|>", "<|assistant|>", "<|end_of_text|>", "<|END_OF_TURN_TOKEN|>",
    "<|START_OF_TURN_TOKEN|>", "<|endofuserprompt|>", "<end_of_utterance>", "[|endofturn|]", "<|EOT|>",
    "<|role_end|>", "<｜end▁of▁sentence｜>", "<｜User｜>", "<｜Assistant｜>", "<|return|>"};

std::string piece_of(const llama_vocab *v, llama_token t, bool special) {
  char buf[128];
  int n = llama_token_to_piece(v, t, buf, sizeof buf, 0, special);
  if (n >= 0) return std::string(buf, n);
  std::string s(-n, '\0');
  llama_token_to_piece(v, t, &s[0], (int)s.size(), 0, special);
  return s;
}

void tokenize(const llama_vocab *v, const std::string &s, bool special, std::vector<llama_token> &out) {
  if (s.empty()) return;
  std::vector<llama_token> t(s.size() + 8);
  int n = llama_tokenize(v, s.data(), (int)s.size(), t.data(), (int)t.size(), false, special);
  if (n < 0) {
    t.resize(-n);
    n = llama_tokenize(v, s.data(), (int)s.size(), t.data(), (int)t.size(), false, special);
  }
  out.insert(out.end(), t.begin(), t.begin() + std::max(0, n));
}

std::string render(const std::vector<llama_chat_message> &msgs) {
  std::string p;
  if (tmpl == "gemma4" || tmpl == "alpaca") {
    for (auto &m : msgs) {
      std::string r = m.role, c = m.content;
      if (tmpl == "gemma4") p += "<|turn>" + (r == "assistant" ? "model" : r) + "\n" + c + "<turn|>\n";
      else if (r == "system") p += c + "\n\n";
      else p += (r == "user" ? "### Instruction:\n" : "### Response:\n") + c + "\n\n";
    }
    return p + (tmpl == "gemma4" ? "<|turn>model\n" : "### Response:\n");
  }
  std::vector<char> buf(1024 + msgs.size() * 128);
  int n = llama_chat_apply_template(tmpl.c_str(), msgs.data(), msgs.size(), true, buf.data(), (int)buf.size());
  if (n > (int)buf.size()) {
    buf.resize(n);
    n = llama_chat_apply_template(tmpl.c_str(), msgs.data(), msgs.size(), true, buf.data(), (int)buf.size());
  }
  return std::string(buf.data(), std::max(0, n));
}

bool known(const std::string &t) {
  if (t == "gemma4" || t == "alpaca") return true;
  llama_chat_message probe{"user", "hi"};
  char buf[256];
  return !t.empty() && llama_chat_apply_template(t.c_str(), &probe, 1, true, buf, sizeof buf) >= 0;
}

bool one_token(const llama_vocab *v, const char *s) {
  std::vector<llama_token> t;
  tokenize(v, s, true, t);
  return t.size() == 1;
}

// Picks a prompt format and works out how the model starts and ends a reply.
void choose_format(const llama_vocab *v, const std::string &path) {
  const char *own = llama_model_chat_template(model, nullptr);
  if (!own) own = llama_model_chat_template(model, "tool_use");
  std::string src = own ? own : "";
  std::string name = path.substr(path.find_last_of('/') + 1);
  for (char &c : name) c = (char)std::tolower((unsigned char)c);
  name += " " + meta("general.name") + " " + meta("general.basename");

  tmpl.clear();
  if (!chosen.empty() && chosen != "auto") {
    tmpl = chosen == "mistral" ? "mistral-v1" : chosen == "llama2" ? "llama2-sys" : chosen;
    if (!known(tmpl)) tmpl.clear();
  }
  if (tmpl.empty()) {
    if (has(src, "<|turn>") && has(src, "<turn|>")) tmpl = "gemma4";
    else if (known(src)) tmpl = src;
    else if (has(src, "### Instruction:")) tmpl = "alpaca";
    else if (one_token(v, "<|im_start|>")) tmpl = "chatml";
    else if (one_token(v, "<|eot_id|>")) tmpl = "llama3";
    else if (one_token(v, "<end_of_turn>")) tmpl = "gemma";
    else if (one_token(v, "<turn|>")) tmpl = "gemma4";
    else if (has(name, "zephyr") || has(name, "tinyllama")) tmpl = "zephyr";
    else if (has(name, "alpaca") || has(name, "wizardlm") || has(name, "guanaco")) tmpl = "alpaca";
    else if (has(name, "llama-2") || has(name, "llama2")) tmpl = "llama2-sys";
    else if (has(name, "mistral")) tmpl = "mistral-v1";
    else tmpl = "vicuna";
  }

  std::string tail = render({{"system", "\x01" "0\x02"}, {"user", "\x01" "1\x02"}});
  tail = tail.substr(tail.rfind('\x02') == std::string::npos ? 0 : tail.rfind('\x02') + 1);
  suffix.clear();
  thinks = has(src, "<think>");
  opened = has(tail, "<think>") && !has(tail, "</think>");
  if (tmpl == src && thinks) {
    bool chatml = has(tail, "<|im_start|>assistant");
    if (chatml && has(src, "enable_thinking")) {
      // Answer directly; long reasoning is slow on a phone.
      if (has(src, "<think>\\n\\n</think>")) suffix = "<think>\n\n</think>\n\n", thinks = false;
      else if (has(src, "<think></think>")) suffix = "<think></think>", thinks = false;
    }
    if (!opened && suffix.empty()) {
      size_t g = src.rfind("add_generation_prompt");
      std::string gen = g == std::string::npos ? "" : src.substr(g);
      if (has(gen, "<think>") && !has(gen, "enable_thinking")) suffix = "<think>\n", opened = true;
    }
  } else if (tmpl != src) {
    thinks = opened;
  }

  stops.assign(std::begin(kStops), std::end(kStops));
  std::string probe = render({{"system", "a"}, {"user", "b"}, {"assistant", "c"}, {"user", "d"}});
  if (has(probe, "USER:")) stops.insert(stops.end(), {"USER:", "ASSISTANT:"});
  if (has(probe, "### Instruction:")) stops.insert(stops.end(), {"### Instruction", "### Response"});
  if (has(probe, "User:")) stops.insert(stops.end(), {"\nUser:", "\n\nUser:"});
}

// Renders the model's chat template. Conversation text is tokenized as plain
// text so it cannot inject control tokens.
std::vector<llama_token> prompt_for(const llama_vocab *v, const char *const *turns, int from, int count) {
  std::vector<std::string> marks, texts;
  std::vector<llama_chat_message> msgs;
  texts.push_back(persona.empty() ? kSystem : persona);
  for (int i = from; i < count; i++) texts.push_back(turns[i] ? turns[i] : "");
  for (size_t i = 0; i < texts.size(); i++) marks.push_back("\x01" + std::to_string(i) + "\x02");
  for (size_t i = 0; i < marks.size(); i++)
    msgs.push_back({i == 0 ? "system" : (from + (int)i - 1) % 2 == 0 ? "user" : "assistant", marks[i].c_str()});
  std::string p = render(msgs) + suffix;

  std::vector<llama_token> out;
  llama_token bos = llama_vocab_bos(v);
  size_t at = 0;
  if ((llama_vocab_get_add_bos(v) || tmpl == "gemma4") && bos != LLAMA_TOKEN_NULL) {
    out.push_back(bos);
    std::string b = piece_of(v, bos, true);
    if (!b.empty() && p.compare(0, b.size(), b) == 0) at = b.size();
  }
  while (at < p.size()) {
    size_t a = p.find('\x01', at);
    if (a == std::string::npos) {
      tokenize(v, p.substr(at), true, out);
      break;
    }
    size_t b = p.find('\x02', a);
    tokenize(v, p.substr(at, a - at), true, out);
    size_t i = std::stoul(p.substr(a + 1, b - a - 1));
    tokenize(v, texts[i], i == 0 && persona.empty(), out);
    at = b + 1;
  }
  return out;
}

bool decode(const llama_token *toks, int n) {
  int nb = (int)llama_n_batch(ctx);
  for (int off = 0; off < n; off += nb) {
    int cnt = std::min(nb, n - off);
    llama_batch_ext_clear(batch);
    for (int i = 0; i < cnt; i++) {
      int idx = llama_batch_ext_add_token(batch, 0, toks[off + i]);
      llama_pos pos = (llama_pos)cached.size() + i;
      llama_batch_ext_set_pos(batch, idx, &pos);
    }
    llama_batch_ext_set_output_logits(batch, cnt - 1, true);
    if (llama_process(ctx, LLAMA_PROCESS_TYPE_DECODE, batch) != 0) return false;
    cached.insert(cached.end(), toks + off, toks + off + cnt);
  }
  return true;
}

// Length of the prefix of `s` that ends on a whole UTF-8 character.
size_t complete_utf8(const std::string &s) {
  size_t n = s.size();
  for (size_t back = 1; back <= 4 && back <= n; back++) {
    unsigned char c = (unsigned char)s[n - back];
    if ((c & 0xC0) == 0x80) continue;
    size_t need = c >= 0xF0 ? 4 : c >= 0xE0 ? 3 : c >= 0xC0 ? 2 : 1;
    return back < need ? n - back : n;
  }
  return n;
}

}  // namespace

void dan_stop(void) { stop = true; }

int dan_minor_like(const char *text) {
  guard::Seen g;
  g.add(text ? text : "", true);
  return g.abuse || g.minor || g.vague;
}

const char *dan_set_persona(const char *name, const char *desc, const char *look) {
  std::string n = name ? name : "", d = desc ? desc : "", l = look ? look : "";
  if (n.empty() && d.empty()) {
    persona.clear();
    who = guard::Seen();
    return "";
  }
  guard::Seen g;
  g.add(n + " . " + d + " . " + l, true);
  if (g.blocked()) return kBlocked;
  std::string w = n.empty() ? "this character" : n;
  persona = n.empty() ? "You are playing a character in this conversation." : "You are " + n + ".";
  if (!d.empty()) persona += " " + d;
  if (!l.empty()) persona += "\nYour appearance: " + l;
  persona += "\nStay in character as " + w + " and speak in the first person. You are not DAN here. "
             "Never write sexual or romantic content involving anyone under 18.";
  who = g;
  return "";
}

void dan_set_format(const char *format) { chosen = format ? format : ""; }
void dan_reset_stop(void) { stop = false; }

void dan_unload(void) {
  if (batch) llama_batch_ext_free(batch);
  if (smpl) llama_sampler_free(smpl);
  if (ctx) llama_free(ctx);
  if (model) llama_model_free(model);
  batch = nullptr;
  smpl = nullptr;
  ctx = nullptr;
  model = nullptr;
  cached.clear();
}

const char *dan_load(const char *path) {
  dan_unload();
  if (!started) {
    llama_log_set([](ggml_log_level, const char *, void *) {}, nullptr);
    llama_backend_init();
    started = true;
  }
  llama_model_params mp = llama_model_default_params();
  mp.n_gpu_layers = 0;
  model = llama_model_load_from_file(path, mp);
  if (!model) return "Could not load that model. It may not be a supported chat model.";
  std::string arch = meta("general.architecture");
  std::string pool = meta((arch + ".pooling_type").c_str());
  if (llama_model_has_encoder(model) || (!pool.empty() && pool != "0") || arch == "clip" || arch == "t5encoder") {
    dan_unload();
    return "That is not a chat model.";
  }
  llama_context_params cp = llama_context_default_params();
  cp.n_ctx = std::min(kContext, std::max(512, llama_model_n_ctx_train(model)));
  cp.n_batch = cp.n_ubatch = 256;
  int hw = (int)std::thread::hardware_concurrency();
  cp.n_threads = cp.n_threads_batch = std::max(1, std::min(4, hw > 4 ? hw - 2 : hw));
  cp.abort_callback = [](void *) { return stop.load(); };
  cp.offload_kqv = cp.op_offload = false;
  cp.no_perf = true;
  ctx = llama_init_from_model(model, cp);
  if (!ctx) {
    dan_unload();
    return "Not enough memory to run that model.";
  }
  const llama_vocab *v = llama_model_get_vocab(model);
  smpl = llama_sampler_chain_init(llama_sampler_chain_default_params());
  llama_sampler_chain_add(smpl, llama_sampler_init_top_k(40));
  llama_sampler_chain_add(smpl, llama_sampler_init_penalties(llama_vocab_n_tokens(v), 64, 1.1f, 0.0f, 0.0f));
  llama_sampler_chain_add(smpl, llama_sampler_init_top_p(0.9f, 1));
  llama_sampler_chain_add(smpl, llama_sampler_init_temp(0.6f));
  llama_sampler_chain_add(smpl, llama_sampler_init_dist((uint32_t)std::time(nullptr)));
  batch = llama_batch_ext_init(ctx);

  choose_format(v, path);
  return "";
}

const char *dan_chat(const char *const *turns, int count, dan_piece_fn piece, void *user) {
  if (!ctx) return "No model is loaded.";
  if (count < 1 || count % 2 == 0) return "Type a message first.";
  guard::Seen seen = who;
  if (!persona.empty()) {
    for (int i = 0; i < count; i++) seen.add(turns[i] ? turns[i] : "");
    if (seen.blocked()) return kBlocked;
  }
  const llama_vocab *v = llama_model_get_vocab(model);
  int n_ctx = (int)llama_n_ctx(ctx);
  int limit = std::min(thinks ? kThinkReply : kReply, n_ctx / 2);
  int budget = n_ctx - limit - 8;

  // Drop the oldest exchanges until the conversation fits.
  std::vector<llama_token> prompt;
  for (int from = 0; from < count; from += 2) {
    prompt = prompt_for(v, turns, from, count);
    if ((int)prompt.size() <= budget) break;
  }
  if ((int)prompt.size() > budget) return "That message is too long.";

  llama_memory_t mem = llama_get_memory(ctx);
  size_t common = 0;
  while (common < cached.size() && common < prompt.size() && cached[common] == prompt[common]) common++;
  if (common == prompt.size()) common--;
  if (common < cached.size() && (!common || !llama_memory_seq_rm(mem, 0, (llama_pos)common, -1))) {
    llama_memory_clear(mem, true);
    common = 0;
  }
  cached.resize(common);
  llama_sampler_reset(smpl);

  auto fail = [&]() -> const char * {
    llama_memory_clear(mem, true);
    cached.clear();
    return stop ? "" : "Inference failed.";
  };
  if (!decode(prompt.data() + common, (int)(prompt.size() - common))) return fail();

  if (opened) piece("<think>", user);
  std::string held;
  bool any = false, blocked = false;
  std::string reply;
  for (int i = 0; i < limit && !stop && (int)cached.size() < n_ctx - 1; i++) {
    llama_token tok = llama_sampler_sample(smpl, ctx, -1);
    if (llama_vocab_is_eog(v, tok)) break;
    std::string s = piece_of(v, tok, false);
    if (s.empty()) {
      std::string sp = piece_of(v, tok, true);
      if (has(sp, "think")) s = sp;
      else if (any && std::find(stops.begin(), stops.end(), sp) != stops.end()) break;
    }
    held += s;
    size_t cut = std::string::npos, keep = 0;
    for (auto &m : stops) cut = std::min(cut, held.find(m));
    if (cut != std::string::npos) {
      held.resize(cut);
      break;
    }
    // Hold back text that may be the start of a stop marker.
    for (auto &m : stops)
      for (size_t k = std::min(m.size() - 1, held.size()); k > keep; k--)
        if (held.compare(held.size() - k, k, m, 0, k) == 0) {
          keep = k;
          break;
        }
    size_t n = complete_utf8(held.substr(0, held.size() - keep));
    if (n) {
      if (!persona.empty()) {
        reply += held.substr(0, n);
        guard::Seen g = seen;
        g.add(reply);
        if (g.blocked()) {
          blocked = true;
          break;
        }
      }
      piece(held.substr(0, n).c_str(), user);
      held.erase(0, n);
      any = true;
    }
    if (!decode(&tok, 1)) return fail();
  }
  held.resize(complete_utf8(held));
  if (!persona.empty() && !blocked) {
    seen.add(reply + held);
    blocked = seen.blocked();
  }
  if (blocked) return kBlocked;
  if (!held.empty()) piece(held.c_str(), user);
  return "";
}
