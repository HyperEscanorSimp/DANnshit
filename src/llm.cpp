#include "llm.h"

#include "llama.h"

#include <algorithm>
#include <cstdio>
#include <ctime>

Llm::Llm(const Config &cfg) : cfg_(cfg) {
  llama_log_set(
      [](ggml_log_level level, const char *text, void *d) {
        if (level == GGML_LOG_LEVEL_ERROR && !static_cast<Llm *>(d)->cancel_) std::fputs(text, stderr);
      },
      this);
  llama_backend_init();
  thread_ = std::thread([this] { run(); });
}

Llm::~Llm() {
  cancel_ = true;
  {
    std::lock_guard<std::mutex> l(mu_);
    quit_ = true;
  }
  cv_.notify_one();
  thread_.join();
  unload();
  llama_backend_free();
  llama_log_set(nullptr, nullptr);
}

void Llm::load(const std::string &path, const std::string &format) {
  std::lock_guard<std::mutex> l(mu_);
  has_warm_ = false;
  pending_load_ = path;
  pending_format_ = format;
  state_ = LlmState::Loading;
  cv_.notify_one();
}

void Llm::unload_model() {
  std::unique_lock<std::mutex> l(mu_);
  has_warm_ = false;
  pending_unload_ = true;
  cv_.notify_one();
  cv_.wait(l, [this] { return !pending_unload_; });
}

void Llm::warm(const std::string &system, bool tools) {
  std::lock_guard<std::mutex> l(mu_);
  if (has_gen_ || !pending_load_.empty() || state_ != LlmState::Ready) return;
  pending_system_ = system;
  pending_tools_ = tools;
  has_warm_ = true;
  cancel_ = false;
  cv_.notify_one();
}

void Llm::generate(const std::string &system, const std::vector<Message> &history, bool tools) {
  std::lock_guard<std::mutex> l(mu_);
  pending_system_ = system;
  pending_history_ = history;
  pending_tools_ = tools;
  has_gen_ = true;
  has_warm_ = false;
  cancel_ = false;
  state_ = LlmState::Busy;
  cv_.notify_one();
}

std::vector<LlmEvent> Llm::poll() {
  std::lock_guard<std::mutex> l(mu_);
  std::vector<LlmEvent> out;
  out.swap(events_);
  return out;
}

void Llm::emit(LlmEvent::Kind k, std::string t) {
  std::lock_guard<std::mutex> l(mu_);
  if (k == LlmEvent::Piece && !events_.empty() && events_.back().kind == LlmEvent::Piece) {
    events_.back().text += t;
    return;
  }
  events_.push_back({k, std::move(t)});
}

void Llm::run() {
  for (;;) {
    std::unique_lock<std::mutex> l(mu_);
    cv_.wait(l, [this] { return quit_ || has_gen_ || has_warm_ || pending_unload_ || !pending_load_.empty(); });
    if (pending_unload_) {
      unload();
      pending_unload_ = false;
      state_ = LlmState::Empty;
      cv_.notify_all();
      continue;
    }
    if (quit_) return;
    if (!pending_load_.empty()) {
      std::string p;
      p.swap(pending_load_);
      std::string f = pending_format_;
      l.unlock();
      do_load(p, f);
    } else if (has_warm_) {
      has_warm_ = false;
      std::string sys = std::move(pending_system_);
      bool tools = pending_tools_;
      l.unlock();
      do_warm(sys, tools);
    } else {
      std::string sys = std::move(pending_system_);
      std::vector<Message> h = std::move(pending_history_);
      bool tools = pending_tools_;
      has_gen_ = false;
      l.unlock();
      do_generate(sys, h, tools);
    }
  }
}

void Llm::unload() {
  if (batch_) llama_batch_ext_free(batch_);
  if (smpl_) llama_sampler_free(smpl_);
  if (ctx_) llama_free(ctx_);
  if (model_) llama_model_free(model_);
  batch_ = nullptr;
  smpl_ = nullptr;
  ctx_ = nullptr;
  model_ = nullptr;
  chat_.reset();
  cached_.clear();
  snap_toks_.clear();
  std::vector<uint8_t>().swap(snap_);
}

static std::string piece_of(const llama_vocab *v, llama_token tok, bool special) {
  char buf[256];
  int n = llama_token_to_piece(v, tok, buf, sizeof buf, 0, special);
  if (n >= 0) return std::string(buf, n);
  std::string s(-n, '\0');
  llama_token_to_piece(v, tok, &s[0], (int)s.size(), 0, special);
  return s;
}

void Llm::do_load(const std::string &path, const std::string &format) {
  unload();
  auto fail = [&](const std::string &why) {
    unload();
    state_ = LlmState::Empty;
    emit(LlmEvent::Failed, why);
  };
  llama_model_params mp = llama_model_default_params();
  mp.n_gpu_layers = 0;
  model_ = llama_model_load_from_file(path.c_str(), mp);
  if (!model_) return fail("Could not load model: " + path);
  if (llama_model_has_encoder(model_)) return fail("Encoder-decoder models are not supported.");

  llama_context_params cp = llama_context_default_params();
  cp.n_ctx = std::min(cfg_.context, std::max(512, llama_model_n_ctx_train(model_)));
  cp.n_batch = 512;
  cp.n_ubatch = 512;
  int hw = (int)std::thread::hardware_concurrency();
  int th = cfg_.threads > 0 ? cfg_.threads : std::max(1, std::min(8, hw > 2 ? hw - 1 : hw));
  cp.n_threads = th;
  cp.n_threads_batch = cfg_.threads > 0 ? th : std::max(th, std::min(8, hw));
  cp.abort_callback = [](void *d) { return static_cast<Llm *>(d)->cancel_.load(); };
  cp.abort_callback_data = this;
  ctx_ = llama_init_from_model(model_, cp);
  if (!ctx_) return fail("Could not create a context for: " + path);

  const llama_vocab *vocab = llama_model_get_vocab(model_);
  smpl_ = llama_sampler_chain_init(llama_sampler_chain_default_params());
  llama_sampler_chain_add(smpl_, llama_sampler_init_top_k(50));
  llama_sampler_chain_add(smpl_, llama_sampler_init_penalties(llama_vocab_n_tokens(vocab), 64, 1.1f, 0.0f, 0.0f));
  llama_sampler_chain_add(smpl_, llama_sampler_init_top_p(0.95f, 1));
  if (cfg_.temperature <= 0) {
    llama_sampler_chain_add(smpl_, llama_sampler_init_greedy());
  } else {
    llama_sampler_chain_add(smpl_, llama_sampler_init_temp(cfg_.temperature));
    llama_sampler_chain_add(smpl_, llama_sampler_init_dist((uint32_t)std::time(nullptr)));
  }
  batch_ = llama_batch_ext_init(ctx_);
  hybrid_ = llama_model_is_hybrid(model_) || llama_model_is_recurrent(model_);

  auto tmpl = [&](const char *name) {
    const char *t = llama_model_chat_template(model_, name);
    return std::string(t ? t : "");
  };
  auto tok_text = [&](llama_token t) { return t == LLAMA_TOKEN_NULL ? std::string() : piece_of(vocab, t, true); };
  std::string src = tmpl(nullptr), tool_src = tmpl("tool_use"), fmt = format;
  if (fmt.empty() || fmt == "auto")
    fmt = src.empty() && tool_src.empty() ? guess_format(path.substr(path.find_last_of('/') + 1)) : "";
  chat_.reset(new ChatTemplate(src, tool_src, tok_text(llama_vocab_bos(vocab)), tok_text(llama_vocab_eos(vocab)), fmt));

  state_ = LlmState::Ready;
  emit(LlmEvent::Loaded, chat_->format());
}

bool Llm::decode(const int32_t *toks, int n, int pos) {
  int nb = (int)llama_n_batch(ctx_);
  for (int off = 0; off < n; off += nb) {
    int cnt = std::min(nb, n - off);
    llama_batch_ext_clear(batch_);
    for (int i = 0; i < cnt; i++) {
      int idx = llama_batch_ext_add_token(batch_, 0, toks[off + i]);
      llama_pos p = pos + off + i;
      llama_batch_ext_set_pos(batch_, idx, &p);
    }
    llama_batch_ext_set_output_logits(batch_, cnt - 1, true);
    if (llama_process(ctx_, LLAMA_PROCESS_TYPE_DECODE, batch_) != 0) return false;
    cached_.insert(cached_.end(), toks + off, toks + off + cnt);
  }
  return true;
}

static void tokenize(const llama_vocab *v, const std::string &s, bool special, std::vector<llama_token> &out) {
  if (s.empty()) return;
  std::vector<llama_token> t(s.size() + 8);
  int n = llama_tokenize(v, s.c_str(), (int)s.size(), t.data(), (int)t.size(), false, special);
  if (n < 0) {
    t.resize(-n);
    n = llama_tokenize(v, s.c_str(), (int)s.size(), t.data(), (int)t.size(), false, special);
  }
  out.insert(out.end(), t.begin(), t.begin() + std::max(0, n));
}

static std::vector<llama_token> tokenize_prompt(const llama_vocab *v, const std::vector<PromptPart> &parts) {
  std::vector<llama_token> out;
  llama_token bos = llama_vocab_bos(v);
  if (llama_vocab_get_add_bos(v) && bos != LLAMA_TOKEN_NULL) out.push_back(bos);
  // Conversation text is tokenized as plain text so it cannot inject control tokens.
  for (size_t i = 0; i < parts.size(); i++) {
    std::string s = parts[i].text;
    if (i == 0 && !out.empty() && !parts[i].input) {
      std::string b = piece_of(v, bos, true);
      if (!b.empty() && s.compare(0, b.size(), b) == 0) s.erase(0, b.size());
    }
    tokenize(v, s, !parts[i].input, out);
  }
  return out;
}

void Llm::do_warm(const std::string &system, bool tools) {
  if (!ctx_ || !cached_.empty()) return;
  const llama_vocab *vocab = llama_model_get_vocab(model_);
  Message a{Role::User, "A", 0, ""}, b{Role::User, "z", 0, ""};
  auto pa = tokenize_prompt(vocab, chat_->render(system, {&a}, tools, cfg_.think));
  auto pb = tokenize_prompt(vocab, chat_->render(system, {&b}, tools, cfg_.think));
  size_t n = 0;
  while (n < pa.size() && n < pb.size() && pa[n] == pb[n]) n++;
  if (n < 64 || (int)n > (int)llama_n_ctx(ctx_) / 2) return;
  n--;
  if (!decode(pa.data(), (int)n, 0)) {
    llama_memory_clear(llama_get_memory(ctx_), true);
    cached_.clear();
    return;
  }
  if (hybrid_) {
    snap_.resize(llama_state_seq_get_size(ctx_, 0));
    snap_.resize(llama_state_seq_get_data(ctx_, snap_.data(), snap_.size(), 0));
    snap_toks_ = cached_;
  }
}

void Llm::do_generate(const std::string &system, const std::vector<Message> &history, bool tools) {
  const llama_vocab *vocab = llama_model_get_vocab(model_);
  int n_ctx = (int)llama_n_ctx(ctx_);
  int limit = std::min(cfg_.think ? cfg_.max_tokens * 2 : cfg_.max_tokens, n_ctx / 2);
  // File writes carry their whole content in the reply, so they get a larger budget.
  int write_limit = tools ? std::max(limit, std::min(2048, n_ctx / 2)) : limit;
  int budget = n_ctx - std::max(limit, std::min(write_limit, n_ctx / 4));

  std::vector<const Message *> turns;
  for (auto &m : history)
    if (m.role != Role::Notice && !m.text.empty()) turns.push_back(&m);

  // Keep the most recent turns that fit in the context window.
  size_t start = turns.size() > 30 ? turns.size() - 30 : 0;
  std::vector<llama_token> prompt;
  std::string tail_text;
  size_t mark = 0;  // tokens before the newest conversation text
  for (;;) {
    while (start + 1 < turns.size() && turns[start]->role != Role::User) start++;
    std::vector<const Message *> window(turns.begin() + start, turns.end());
    auto parts = chat_->render(system, window, tools, cfg_.think);
    prompt = tokenize_prompt(vocab, parts);
    mark = 0;
    if (hybrid_) {
      size_t last = parts.size();
      while (last > 0 && !parts[last - 1].input) last--;
      if (last > 1) {
        std::vector<PromptPart> head(parts.begin(), parts.begin() + last - 1);
        mark = tokenize_prompt(vocab, head).size();
      }
    }
    tail_text.clear();
    for (auto &p : parts) tail_text += p.text;
    if (tail_text.size() > 64) tail_text.erase(0, tail_text.size() - 64);
    if ((int)prompt.size() <= budget || start + 1 >= turns.size()) break;
    start++;
  }
  if (prompt.empty() || (int)prompt.size() > n_ctx - 32) {
    state_ = LlmState::Ready;
    emit(LlmEvent::Done, "That message is too long for the model's context window.");
    return;
  }

  size_t common = 0;
  while (common < cached_.size() && common < prompt.size() && cached_[common] == prompt[common]) common++;
  if (common == prompt.size()) common--;
  llama_memory_t mem = llama_get_memory(ctx_);
  if (common < cached_.size() && !llama_memory_seq_rm(mem, 0, (llama_pos)common, -1)) {
    llama_memory_clear(mem, true);
    common = 0;
    if (!snap_.empty() && snap_toks_.size() < prompt.size() &&
        std::equal(snap_toks_.begin(), snap_toks_.end(), prompt.begin())) {
      if (llama_state_seq_set_data(ctx_, snap_.data(), snap_.size(), 0) > 0) {
        cached_ = snap_toks_;
        common = cached_.size();
      } else {
        llama_memory_clear(mem, true);
      }
    }
  }
  cached_.resize(common);
  llama_sampler_reset(smpl_);

  auto fail = [&] {
    llama_memory_clear(mem, true);
    cached_.clear();
    state_ = LlmState::Ready;
    emit(LlmEvent::Done, cancel_ ? "" : "Inference failed.");
  };

  if (mark > common && mark < prompt.size()) {
    if (!decode(prompt.data() + common, (int)(mark - common), (int)common)) return fail();
    common = mark;
    snap_.resize(llama_state_seq_get_size(ctx_, 0));
    snap_.resize(llama_state_seq_get_data(ctx_, snap_.data(), snap_.size(), 0));
    snap_toks_ = cached_;
  }
  if (!decode(prompt.data() + common, (int)(prompt.size() - common), (int)common)) return fail();

  // Some templates open a reasoning block in the prompt itself.
  size_t open = tail_text.rfind("<think>");
  bool thinking = open != std::string::npos && tail_text.find("</think>", open) == std::string::npos;
  if (thinking) emit(LlmEvent::Piece, "<think>");

  std::string tail, held, seen;
  const auto &stops = chat_->stops();
  for (int i = 0; i < limit && !cancel_ && (int)cached_.size() < n_ctx - 1; i++) {
    llama_token tok = llama_sampler_sample(smpl_, ctx_, -1);
    if (llama_vocab_is_eog(vocab, tok)) break;
    std::string piece = piece_of(vocab, tok, false);
    if (piece.empty()) {
      // Some models mark tool-call and reasoning tags as control tokens.
      std::string s = piece_of(vocab, tok, true);
      if (s.find("tool_call") != std::string::npos || s.find("think") != std::string::npos) piece = s;
    }
    if (!stops.empty() && !piece.empty()) {
      held += piece;
      size_t cut = std::string::npos;
      for (auto &s : stops) cut = std::min(cut, held.find(s));
      if (cut != std::string::npos) {
        held.resize(cut);
        break;
      }
      size_t keep = 0;
      for (auto &s : stops)
        for (size_t k = 1; k < s.size() && k <= held.size(); k++)
          if (held.compare(held.size() - k, k, s, 0, k) == 0) keep = std::max(keep, k);
      piece = held.substr(0, held.size() - keep);
      held.erase(0, piece.size());
    }
    if (!piece.empty()) {
      if (limit < write_limit) {
        seen += piece;
        if (seen.size() > 256) seen.erase(0, seen.size() - 256);
        if (seen.find("<function=write_file>") != std::string::npos || seen.find("write_file(") != std::string::npos ||
            (seen.find("\"write_file\"") != std::string::npos && seen.find("\"name\"") != std::string::npos))
          limit = write_limit;
      }
      tail += piece;
      if (tail.size() > 64) tail.erase(0, tail.size() - 64);
      emit(LlmEvent::Piece, piece);
      size_t to = tail.rfind("<think>"), tc = tail.rfind("</think>");
      if (to != std::string::npos || tc != std::string::npos)
        thinking = tc == std::string::npos || (to != std::string::npos && to > tc);
      if (tools && !thinking && (tail.find("</tool_call>") != std::string::npos ||
                    tail.find("<|tool_call_end|>") != std::string::npos))
        break;
    }
    if (!decode(&tok, 1, (int)cached_.size())) return fail();
  }
  if (!held.empty()) emit(LlmEvent::Piece, held);
  state_ = LlmState::Ready;
  emit(LlmEvent::Done);
}
