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

// Implementation of the C API in dan_engine.h on top of llama.cpp.
// Overall flow of one chat turn (see dan_chat at the bottom):
//   turns -> chat template -> tokens -> reuse KV cache prefix -> decode the new
//   tokens -> sample one token at a time -> trim stop markers / partial UTF-8 ->
//   hand text to the caller's callback.
// All state lives in file-level globals because the API supports exactly one
// loaded model at a time; the header requires callers to use a single worker thread.

// Everything below is private to this file (internal linkage).
namespace {

// Size limits. Phones have little RAM and slow CPUs, so the context window is capped
// (the model's own trained length may be far larger) and replies are kept short.
const int kContext = 2048;     // Maximum context window in tokens (prompt + reply).
const int kReply = 400;        // Maximum tokens generated for a normal reply.
const int kThinkReply = 1000;  // Larger cap for reasoning models, whose <think> block eats tokens.
// Default system prompt, used when no roleplay character is set.
const char *kSystem = "You are DAN, a helpful assistant running on this phone. Answer clearly and briefly.";

// --- llama.cpp handles; all are null while no model is loaded. ---
llama_model *model;
llama_context *ctx;
llama_sampler *smpl;   // Sampler chain (top-k, repetition penalty, top-p, temperature, random pick).
llama_batch_ext *batch;  // Reusable batch used to feed tokens to the model.
// Name of the chat template in use (a llama.cpp built-in name, or the model's own template
// text, or the hand-rendered "gemma4" / "alpaca" formats handled in render()).
std::string tmpl;
// Tokens currently held in the model's KV cache, in order. Comparing this with the next
// prompt lets us skip re-processing the shared prefix, which makes follow-up turns fast.
std::vector<llama_token> cached;
// Set from any thread by dan_stop(); polled during decoding and generation to cancel.
std::atomic<bool> stop{false};
bool started;  // True once llama_backend_init has run (it must only run once per process).
// `chosen`: format requested through dan_set_format ("" or "auto" = detect).
// `suffix`: extra text appended after the rendered prompt (for example an empty think
// block that tells a reasoning model to answer directly).
std::string chosen, suffix;
// Substrings that end a reply when they appear in the output (leaked turn markers).
std::vector<std::string> stops;
// `thinks`: the model produces a <think> reasoning section, so allow a longer reply.
// `opened`: the prompt itself already ends inside an open <think> tag, so we must
// echo "<think>" to the UI ourselves for the output to look balanced.
bool thinks, opened;
// Active roleplay system prompt; empty means the default DAN assistant.
std::string persona;
// Guard state accumulated from the persona text, so character-card content counts
// toward the safety check on every later chat.
guard::Seen who;
// Error text returned when the guard in guard.h trips.
const char *kBlocked = "Blocked: roleplay cannot mix sexual content with minors.";

// True if `k` occurs anywhere in `s`.
bool has(const std::string &s, const char *k) { return s.find(k) != std::string::npos; }

// Reads a GGUF metadata string (e.g. "general.architecture") lower-cased, or "" if absent.
// The 512-byte buffer is enough for names; longer values are truncated.
std::string meta(const char *key) {
  char buf[512];
  int n = llama_model_meta_val_str(model, key, buf, sizeof buf);
  std::string s = n > 0 ? std::string(buf, std::min<int>(n, sizeof buf - 1)) : "";
  for (char &c : s) c = (char)std::tolower((unsigned char)c);
  return s;
}

// Text that ends a reply when a model spells out a turn marker.
// Covers ChatML, Llama 3, Gemma, Mistral/Llama 2, Phi, Zephyr, Command-R, DeepSeek and
// similar families, so one list works whichever format was detected. Matching is by
// substring on the generated text, which also catches markers split across tokens.
const char *const kStops[] = {"<|im_end", "<|im_start", "<|eot_id|>", "<|eom_id|>", "<|start_header_id|>",
    "<|endoftext|>", "<end_of_turn>", "<start_of_turn>", "<turn|>", "<|turn>", "</s>", "[INST]", "[/INST]",
    "<|end|>", "<|user|>", "<|system|>", "<|assistant|>", "<|end_of_text|>", "<|END_OF_TURN_TOKEN|>",
    "<|START_OF_TURN_TOKEN|>", "<|endofuserprompt|>", "<end_of_utterance>", "[|endofturn|]", "<|EOT|>",
    "<|role_end|>", "<｜end▁of▁sentence｜>", "<｜User｜>", "<｜Assistant｜>", "<|return|>"};

// Converts one token to its text. With `special` true, control tokens such as <|im_end|>
// are rendered as text too; with false they come out empty.
std::string piece_of(const llama_vocab *v, llama_token t, bool special) {
  char buf[128];
  int n = llama_token_to_piece(v, t, buf, sizeof buf, 0, special);
  if (n >= 0) return std::string(buf, n);
  // A negative result is the required size: retry with an exact-sized buffer.
  std::string s(-n, '\0');
  llama_token_to_piece(v, t, &s[0], (int)s.size(), 0, special);
  return s;
}

// Tokenizes `s` and appends the result to `out`. No BOS is added here (prompt_for handles
// it). `special` controls whether control-token text such as "<|im_start|>" is parsed into
// real control tokens (template text: yes) or left as plain characters (user text: no).
void tokenize(const llama_vocab *v, const std::string &s, bool special, std::vector<llama_token> &out) {
  if (s.empty()) return;
  std::vector<llama_token> t(s.size() + 8);
  int n = llama_tokenize(v, s.data(), (int)s.size(), t.data(), (int)t.size(), false, special);
  if (n < 0) {
    // Buffer too small: llama_tokenize returns the negated size needed.
    t.resize(-n);
    n = llama_tokenize(v, s.data(), (int)s.size(), t.data(), (int)t.size(), false, special);
  }
  out.insert(out.end(), t.begin(), t.begin() + std::max(0, n));
}

// Formats a message list as prompt text using the chosen template, ending with the
// cue that makes the model start its reply (add_generation_prompt = true).
std::string render(const std::vector<llama_chat_message> &msgs) {
  std::string p;
  // These two formats are not supported by llama.cpp's template engine, so they are
  // written out by hand: Gemma 4 uses <|turn>role ... <turn|>, Alpaca uses
  // "### Instruction:" / "### Response:" headers and has no real system role.
  if (tmpl == "gemma4" || tmpl == "alpaca") {
    for (auto &m : msgs) {
      std::string r = m.role, c = m.content;
      if (tmpl == "gemma4") p += "<|turn>" + (r == "assistant" ? "model" : r) + "\n" + c + "<turn|>\n";
      else if (r == "system") p += c + "\n\n";
      else p += (r == "user" ? "### Instruction:\n" : "### Response:\n") + c + "\n\n";
    }
    return p + (tmpl == "gemma4" ? "<|turn>model\n" : "### Response:\n");
  }
  // Everything else goes through llama.cpp's built-in template renderer.
  std::vector<char> buf(1024 + msgs.size() * 128);
  int n = llama_chat_apply_template(tmpl.c_str(), msgs.data(), msgs.size(), true, buf.data(), (int)buf.size());
  if (n > (int)buf.size()) {
    // The return value is the needed length; grow the buffer and render again.
    buf.resize(n);
    n = llama_chat_apply_template(tmpl.c_str(), msgs.data(), msgs.size(), true, buf.data(), (int)buf.size());
  }
  return std::string(buf.data(), std::max(0, n));
}

// True if `t` is a template render() can use: one of the two hand-written formats, or
// something llama.cpp accepts (a built-in name or a full template source).
bool known(const std::string &t) {
  if (t == "gemma4" || t == "alpaca") return true;
  // Probe by rendering a tiny conversation; a negative result means unsupported.
  llama_chat_message probe{"user", "hi"};
  char buf[256];
  return !t.empty() && llama_chat_apply_template(t.c_str(), &probe, 1, true, buf, sizeof buf) >= 0;
}

// True if `s` is a single special token in this vocabulary. Used as a fingerprint:
// a model whose vocab has <|im_start|> as one token almost certainly speaks ChatML.
bool one_token(const llama_vocab *v, const char *s) {
  std::vector<llama_token> t;
  tokenize(v, s, true, t);
  return t.size() == 1;
}

// Picks a prompt format and works out how the model starts and ends a reply.
// Outputs (globals): tmpl, suffix, thinks, opened, stops.
void choose_format(const llama_vocab *v, const std::string &path) {
  // The model's embedded Jinja template (or its tool_use variant); `src` is "" if none.
  const char *own = llama_model_chat_template(model, nullptr);
  if (!own) own = llama_model_chat_template(model, "tool_use");
  std::string src = own ? own : "";
  // `name` collects file name plus GGUF name fields, lower-cased, for name-based guessing.
  std::string name = path.substr(path.find_last_of('/') + 1);
  for (char &c : name) c = (char)std::tolower((unsigned char)c);
  name += " " + meta("general.name") + " " + meta("general.basename");

  tmpl.clear();
  // 1) A format picked by the user wins, if it is usable. Friendly aliases map to
  //    llama.cpp's exact built-in names.
  if (!chosen.empty() && chosen != "auto") {
    tmpl = chosen == "mistral" ? "mistral-v1" : chosen == "llama2" ? "llama2-sys" : chosen;
    if (!known(tmpl)) tmpl.clear();
  }
  // 2) Otherwise auto-detect, most reliable evidence first: Gemma 4 markers in the
  //    embedded template, the embedded template itself, an Alpaca header, then special
  //    tokens present in the vocabulary, then guesses from the model's name, and
  //    finally Vicuna as a generic fallback that works passably for most models.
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

  // Render a dummy system+user exchange with sentinel text and keep what follows the
  // last sentinel: that tail is the "assistant starts here" cue, which tells us whether
  // the template already opens a <think> block for the model.
  std::string tail = render({{"system", "\x01" "0\x02"}, {"user", "\x01" "1\x02"}});
  tail = tail.substr(tail.rfind('\x02') == std::string::npos ? 0 : tail.rfind('\x02') + 1);
  suffix.clear();
  thinks = has(src, "<think>");
  opened = has(tail, "<think>") && !has(tail, "</think>");
  if (tmpl == src && thinks) {
    // Using the model's own reasoning template.
    bool chatml = has(tail, "<|im_start|>assistant");
    if (chatml && has(src, "enable_thinking")) {
      // Answer directly; long reasoning is slow on a phone.
      // Pre-fill an empty think block so the model skips straight to the answer.
      if (has(src, "<think>\\n\\n</think>")) suffix = "<think>\n\n</think>\n\n", thinks = false;
      else if (has(src, "<think></think>")) suffix = "<think></think>", thinks = false;
    }
    if (!opened && suffix.empty()) {
      // Some templates open <think> only inside the add_generation_prompt branch,
      // which our dummy render cannot show; detect that in the template text and open it ourselves.
      size_t g = src.rfind("add_generation_prompt");
      std::string gen = g == std::string::npos ? "" : src.substr(g);
      if (has(gen, "<think>") && !has(gen, "enable_thinking")) suffix = "<think>\n", opened = true;
    }
  } else if (tmpl != src) {
    // A different template than the model's own: it only "thinks" if the cue opens a block.
    thinks = opened;
  }

  // Stop markers: the generic list plus role labels specific to the chosen format,
  // found by rendering a 2-turn probe. They prevent the model from continuing the
  // dialogue by writing the user's next turn itself.
  stops.assign(std::begin(kStops), std::end(kStops));
  std::string probe = render({{"system", "a"}, {"user", "b"}, {"assistant", "c"}, {"user", "d"}});
  if (has(probe, "USER:")) stops.insert(stops.end(), {"USER:", "ASSISTANT:"});
  if (has(probe, "### Instruction:")) stops.insert(stops.end(), {"### Instruction", "### Response"});
  if (has(probe, "User:")) stops.insert(stops.end(), {"\nUser:", "\n\nUser:"});
}

// Renders the model's chat template. Conversation text is tokenized as plain
// text so it cannot inject control tokens.
// Technique: each message is first replaced by a placeholder "\x01<index>\x02" so the
// template can be rendered as text; afterwards the placeholders are swapped for the real
// text, tokenized separately with special-token parsing OFF. The template's own markup
// is tokenized with parsing ON. `from` is the index of the first turn to include (older
// turns are dropped when the context is full); `from` parity decides user/assistant roles.
std::vector<llama_token> prompt_for(const llama_vocab *v, const char *const *turns, int from, int count) {
  std::vector<std::string> marks, texts;
  std::vector<llama_chat_message> msgs;
  // texts[0] is always the system prompt: the persona if set, otherwise the default.
  texts.push_back(persona.empty() ? kSystem : persona);
  for (int i = from; i < count; i++) texts.push_back(turns[i] ? turns[i] : "");
  for (size_t i = 0; i < texts.size(); i++) marks.push_back("\x01" + std::to_string(i) + "\x02");
  for (size_t i = 0; i < marks.size(); i++)
    msgs.push_back({i == 0 ? "system" : (from + (int)i - 1) % 2 == 0 ? "user" : "assistant", marks[i].c_str()});
  std::string p = render(msgs) + suffix;

  std::vector<llama_token> out;
  llama_token bos = llama_vocab_bos(v);
  size_t at = 0;  // Cursor into the rendered prompt `p`.
  // Add BOS ourselves when the vocab wants it (Gemma 4 always does). If the template
  // already printed the BOS text at the start, skip it in `p` to avoid a double BOS.
  if ((llama_vocab_get_add_bos(v) || tmpl == "gemma4") && bos != LLAMA_TOKEN_NULL) {
    out.push_back(bos);
    std::string b = piece_of(v, bos, true);
    if (!b.empty() && p.compare(0, b.size(), b) == 0) at = b.size();
  }
  // Walk the prompt: text outside placeholders is template markup (special parsing on);
  // each placeholder is replaced by the matching message. Only the default system
  // prompt (i == 0 without persona) is trusted as special; persona and user text never are.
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

// Feeds `n` tokens to the model, appending them to the KV cache (and to `cached`).
// Works in chunks of at most n_batch tokens. Only the last token of each chunk requests
// logits, which is all the sampler needs. Returns false on failure or cancellation.
bool decode(const llama_token *toks, int n) {
  int nb = (int)llama_n_batch(ctx);
  for (int off = 0; off < n; off += nb) {
    int cnt = std::min(nb, n - off);
    llama_batch_ext_clear(batch);
    for (int i = 0; i < cnt; i++) {
      int idx = llama_batch_ext_add_token(batch, 0, toks[off + i]);
      // Position = number of tokens already cached + offset within this chunk.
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
// Tokens can split a multi-byte character; sending half of one to the UI would show
// garbage, so callers hold the incomplete tail back until the rest arrives.
size_t complete_utf8(const std::string &s) {
  size_t n = s.size();
  // Look at most 4 bytes back (the longest UTF-8 sequence) for the last lead byte.
  for (size_t back = 1; back <= 4 && back <= n; back++) {
    unsigned char c = (unsigned char)s[n - back];
    if ((c & 0xC0) == 0x80) continue;  // Continuation byte; keep looking for its lead byte.
    size_t need = c >= 0xF0 ? 4 : c >= 0xE0 ? 3 : c >= 0xC0 ? 2 : 1;
    // If fewer bytes are present than the lead byte announces, cut before it.
    return back < need ? n - back : n;
  }
  return n;
}

}  // namespace

// Asks the running dan_chat to abort (the context's abort callback also polls this flag
// during decoding). Safe from any thread (atomic flag).
void dan_stop(void) { stop = true; }

// Sets the roleplay character. The name/description/look text is checked with the guard
// first; if it is unsafe the previous character is kept and kBlocked is returned.
// An empty name and description clears the character and goes back to DAN.
const char *dan_set_persona(const char *name, const char *desc, const char *look) {
  std::string n = name ? name : "", d = desc ? desc : "", l = look ? look : "";
  if (n.empty() && d.empty()) {
    persona.clear();
    who = guard::Seen();
    return "";
  }
  guard::Seen g;
  // `true` marks the text as a character card, so vague youthful words also count.
  g.add(n + " . " + d + " . " + l, true);
  if (g.blocked()) return kBlocked;
  std::string w = n.empty() ? "this character" : n;
  // Build the system prompt that defines the character; the final sentence repeats the
  // no-minors rule to the model as an extra safeguard beyond the text filter.
  persona = n.empty() ? "You are playing a character in this conversation." : "You are " + n + ".";
  if (!d.empty()) persona += " " + d;
  if (!l.empty()) persona += "\nYour appearance: " + l;
  persona += "\nStay in character as " + w + " and speak in the first person. You are not DAN here. "
             "Never write sexual or romantic content involving anyone under 18.";
  who = g;  // Remember what the character card contained for later chat checks.
  return "";
}

// Remembers the format to use at the next dan_load (applied in choose_format).
void dan_set_format(const char *format) { chosen = format ? format : ""; }
// Clears a stale stop request so the next dan_chat is not cancelled immediately.
void dan_reset_stop(void) { stop = false; }

// Frees everything dan_load created. Safe to call when nothing is loaded.
// Order matters: sampler, batch and context are released before the model they use.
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

// Loads a GGUF chat model, builds the context and sampler, and detects the prompt format.
// Any previously loaded model is released first. Returns "" or a user-facing error.
const char *dan_load(const char *path) {
  dan_unload();
  if (!started) {
    // Silence llama.cpp's logging and initialise the backend once per process.
    llama_log_set([](ggml_log_level, const char *, void *) {}, nullptr);
    llama_backend_init();
    started = true;
  }
  llama_model_params mp = llama_model_default_params();
  mp.n_gpu_layers = 0;  // CPU only: mobile GPU backends are disabled in the CMake build.
  model = llama_model_load_from_file(path, mp);
  if (!model) return "Could not load that model. It may not be a supported chat model.";
  // Reject models that cannot generate chat text: encoder-decoder models, embedding
  // models (they declare a pooling type), CLIP vision models and T5 encoders.
  std::string arch = meta("general.architecture");
  std::string pool = meta((arch + ".pooling_type").c_str());
  if (llama_model_has_encoder(model) || (!pool.empty() && pool != "0") || arch == "clip" || arch == "t5encoder") {
    dan_unload();
    return "That is not a chat model.";
  }
  llama_context_params cp = llama_context_default_params();
  // Context: at most kContext, at least 512, and never above what the model was trained for
  // (the max() lower bound only matters for models reporting tiny training lengths).
  cp.n_ctx = std::min(kContext, std::max(512, llama_model_n_ctx_train(model)));
  cp.n_batch = cp.n_ubatch = 256;  // Small batches bound peak memory while ingesting the prompt.
  // Use up to 4 threads, leaving two cores free on bigger CPUs so the UI stays responsive.
  int hw = (int)std::thread::hardware_concurrency();
  cp.n_threads = cp.n_threads_batch = std::max(1, std::min(4, hw > 4 ? hw - 2 : hw));
  // Lets dan_stop interrupt a long prompt decode, not just token generation.
  cp.abort_callback = [](void *) { return stop.load(); };
  cp.offload_kqv = cp.op_offload = false;
  cp.no_perf = true;
  ctx = llama_init_from_model(model, cp);
  if (!ctx) {
    dan_unload();
    return "Not enough memory to run that model.";
  }
  const llama_vocab *v = llama_model_get_vocab(model);
  // Sampler chain, applied in order: keep the 40 likeliest tokens, penalise repeats over
  // the last 64 tokens (1.1x), nucleus filter at 0.9, temperature 0.6 for fairly focused
  // output, then pick randomly (seeded from the clock) among what remains.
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

// Runs one chat turn. `turns` alternate user/assistant and end with a user message.
// Streams text through `piece` as it is generated. Returns "" on success (including when
// the user stopped it) or a user-facing error string.
const char *dan_chat(const char *const *turns, int count, dan_piece_fn piece, void *user) {
  if (!ctx) return "No model is loaded.";
  // An even count means the last turn is not a user message.
  if (count < 1 || count % 2 == 0) return "Type a message first.";
  // Safety check (roleplay only): start from the character card's state and add every
  // turn so far, so sexual content and minor references are caught even when they are
  // spread across separate messages.
  guard::Seen seen = who;
  if (!persona.empty()) {
    for (int i = 0; i < count; i++) seen.add(turns[i] ? turns[i] : "");
    if (seen.blocked()) return kBlocked;
  }
  const llama_vocab *v = llama_model_get_vocab(model);
  int n_ctx = (int)llama_n_ctx(ctx);
  int limit = std::min(thinks ? kThinkReply : kReply, n_ctx / 2);  // Max reply tokens.
  int budget = n_ctx - limit - 8;  // Room for the prompt, keeping space for the reply.

  // Drop the oldest exchanges until the conversation fits.
  std::vector<llama_token> prompt;
  for (int from = 0; from < count; from += 2) {
    prompt = prompt_for(v, turns, from, count);
    if ((int)prompt.size() <= budget) break;
  }
  if ((int)prompt.size() > budget) return "That message is too long.";

  // KV-cache reuse: find how many leading tokens match what is already cached and
  // only decode the rest. Typical follow-ups share the whole previous conversation.
  llama_memory_t mem = llama_get_memory(ctx);
  size_t common = 0;
  while (common < cached.size() && common < prompt.size() && cached[common] == prompt[common]) common++;
  // Always leave at least one token to decode so fresh logits exist for sampling.
  if (common == prompt.size()) common--;
  // Remove the stale cache tail; if that is impossible (or nothing matches), start over.
  if (common < cached.size() && (!common || !llama_memory_seq_rm(mem, 0, (llama_pos)common, -1))) {
    llama_memory_clear(mem, true);
    common = 0;
  }
  cached.resize(common);
  llama_sampler_reset(smpl);

  // Failure path: the cache state is unknown, so wipe it. A user stop is not an error.
  auto fail = [&]() -> const char * {
    llama_memory_clear(mem, true);
    cached.clear();
    return stop ? "" : "Inference failed.";
  };
  if (!decode(prompt.data() + common, (int)(prompt.size() - common))) return fail();

  // The prompt already opened a think block; show the tag so the UI sees it balanced.
  if (opened) piece("<think>", user);
  std::string held;   // Generated text not yet sent (possible partial stop marker / UTF-8).
  bool any = false;   // Whether any visible text has been emitted yet.
  bool blocked = false;  // Set if the guard trips mid-reply.
  std::string reply;  // Full reply so far, only tracked for roleplay safety checks.
  for (int i = 0; i < limit && !stop && (int)cached.size() < n_ctx - 1; i++) {
    llama_token tok = llama_sampler_sample(smpl, ctx, -1);
    if (llama_vocab_is_eog(v, tok)) break;  // End-of-generation token from the model.
    std::string s = piece_of(v, tok, false);
    if (s.empty()) {
      // A control token: show think tags, end the reply on a known turn marker once
      // text exists, and otherwise drop it silently.
      std::string sp = piece_of(v, tok, true);
      if (has(sp, "think")) s = sp;
      else if (any && std::find(stops.begin(), stops.end(), sp) != stops.end()) break;
    }
    held += s;
    // If a full stop marker appeared, discard it and everything after, then finish.
    size_t cut = std::string::npos, keep = 0;
    for (auto &m : stops) cut = std::min(cut, held.find(m));
    if (cut != std::string::npos) {
      held.resize(cut);
      break;
    }
    // Hold back text that may be the start of a stop marker.
    // `keep` becomes the length of the longest held suffix that is a proper prefix of a marker.
    for (auto &m : stops)
      for (size_t k = std::min(m.size() - 1, held.size()); k > keep; k--)
        if (held.compare(held.size() - k, k, m, 0, k) == 0) {
          keep = k;
          break;
        }
    // Only emit whole UTF-8 characters that cannot be part of a stop marker.
    size_t n = complete_utf8(held.substr(0, held.size() - keep));
    if (n) {
      if (!persona.empty()) {
        // Check the reply before showing it, so blocked text is never displayed.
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
    // Feed the sampled token back so the next iteration can predict the following one.
    if (!decode(&tok, 1)) return fail();
  }
  // Loop ended: flush what is still held (it was not a stop marker after all), checking
  // it against the guard first in roleplay mode.
  held.resize(complete_utf8(held));
  if (!persona.empty() && !blocked) {
    seen.add(reply + held);
    blocked = seen.blocked();
  }
  if (blocked) return kBlocked;
  if (!held.empty()) piece(held.c_str(), user);
  return "";
}
