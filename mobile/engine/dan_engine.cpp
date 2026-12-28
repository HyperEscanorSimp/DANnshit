#include "dan_engine.h"

#include "llama.h"

#include <algorithm>
#include <atomic>
#include <ctime>
#include <string>
#include <thread>
#include <vector>

namespace {

const int kContext = 2048;
const int kReply = 320;
const char *kSystem = "You are DAN, a helpful assistant running on this phone. Answer clearly and briefly.";

llama_model *model;
llama_context *ctx;
llama_sampler *smpl;
llama_batch_ext *batch;
std::string tmpl;
std::vector<llama_token> cached;
std::atomic<bool> stop{false};
bool started;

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

// Renders the model's chat template. Conversation text is tokenized as plain
// text so it cannot inject control tokens.
std::vector<llama_token> prompt_for(const llama_vocab *v, const char *const *turns, int from, int count) {
  std::vector<std::string> marks, texts;
  std::vector<llama_chat_message> msgs;
  texts.push_back(kSystem);
  for (int i = from; i < count; i++) texts.push_back(turns[i] ? turns[i] : "");
  for (size_t i = 0; i < texts.size(); i++) marks.push_back("\x01" + std::to_string(i) + "\x02");
  for (size_t i = 0; i < marks.size(); i++)
    msgs.push_back({i == 0 ? "system" : (from + (int)i - 1) % 2 == 0 ? "user" : "assistant", marks[i].c_str()});
  std::vector<char> buf(1024 + marks.size() * 128);
  int n = llama_chat_apply_template(tmpl.c_str(), msgs.data(), msgs.size(), true, buf.data(), (int)buf.size());
  if (n > (int)buf.size()) {
    buf.resize(n);
    n = llama_chat_apply_template(tmpl.c_str(), msgs.data(), msgs.size(), true, buf.data(), (int)buf.size());
  }
  std::string p(buf.data(), std::max(0, n));

  std::vector<llama_token> out;
  llama_token bos = llama_vocab_bos(v);
  size_t at = 0;
  if (llama_vocab_get_add_bos(v) && bos != LLAMA_TOKEN_NULL) {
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
    tokenize(v, texts[i], i == 0, out);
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
  if (!model) return "Could not load that model.";
  if (llama_model_has_encoder(model)) {
    dan_unload();
    return "That kind of model is not supported.";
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

  const char *t = llama_model_chat_template(model, nullptr);
  tmpl = t ? t : "chatml";
  llama_chat_message probe{"user", "hi"};
  char buf[256];
  if (llama_chat_apply_template(tmpl.c_str(), &probe, 1, true, buf, sizeof buf) < 0) tmpl = "chatml";
  return "";
}

const char *dan_chat(const char *const *turns, int count, dan_piece_fn piece, void *user) {
  if (!ctx) return "No model is loaded.";
  if (count < 1 || count % 2 == 0) return "Type a message first.";
  const llama_vocab *v = llama_model_get_vocab(model);
  int n_ctx = (int)llama_n_ctx(ctx);
  int budget = n_ctx - kReply - 8;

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

  std::string held;
  for (int i = 0; i < kReply && !stop && (int)cached.size() < n_ctx - 1; i++) {
    llama_token tok = llama_sampler_sample(smpl, ctx, -1);
    if (llama_vocab_is_eog(v, tok)) break;
    std::string s = piece_of(v, tok, false);
    if (s.empty()) {
      std::string sp = piece_of(v, tok, true);
      if (sp.find("think") != std::string::npos) s = sp;
    }
    held += s;
    size_t n = complete_utf8(held);
    if (n) {
      piece(held.substr(0, n).c_str(), user);
      held.erase(0, n);
    }
    if (!decode(&tok, 1)) return fail();
  }
  return "";
}
