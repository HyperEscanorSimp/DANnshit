#ifdef _WIN32
#ifndef _WIN32_WINNT
#define _WIN32_WINNT 0x0A00
#elif _WIN32_WINNT < 0x0603
#undef _WIN32_WINNT
#define _WIN32_WINNT 0x0A00
#endif
#endif

#include "llm.h"

#include "gpu.h"

#include "gguf.h"
#include "llama.h"

#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstdio>
#include <cstdint>
#include <cstdlib>
#include <cstring>
#include <ctime>
#include <fstream>
#include <set>
#include <string>
#include <sys/stat.h>
#include <sys/statvfs.h>
#include <unistd.h>
#include <fcntl.h>
#ifdef __linux__
#include <sys/mman.h>
#endif
#ifdef _WIN32
#include <windows.h>
#include <psapi.h>
#endif

Llm::Llm(const Config &cfg) : cfg_(cfg) {
  llama_log_set(
      [](ggml_log_level level, const char *text, void *d) {
        if (level == GGML_LOG_LEVEL_ERROR && !static_cast<Llm *>(d)->cancel_) std::fputs(text, stderr);
      },
      this);
  llama_backend_init();
  int fd[2];
#ifdef _WIN32
  if (pipe2(fd, 0) == 0) wake_r_ = fd[0], wake_w_ = fd[1];
#else
  if (pipe2(fd, O_CLOEXEC | O_NONBLOCK) == 0) wake_r_ = fd[0], wake_w_ = fd[1];
#endif
  thread_ = std::thread([this] { run(); });
}

Llm::~Llm() {
  cancel_ = true;
  stop_gpu_bench();
  {
    std::lock_guard<std::mutex> l(mu_);
    quit_ = true;
  }
  cv_.notify_one();
  thread_.join();
  if (wake_r_ >= 0) close(wake_r_), close(wake_w_);
  wake_r_ = wake_w_ = -1;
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

void Llm::warm(const std::string &system, bool tools, const std::vector<Message> &history, bool direct) {
  std::lock_guard<std::mutex> l(mu_);
  if (has_gen_ || !pending_load_.empty() || state_ != LlmState::Ready) return;
  pending_system_ = system;
  pending_history_ = history;
  pending_tools_ = tools;
  pending_direct_ = direct;
  has_warm_ = true;
  cancel_ = false;
  cv_.notify_one();
}

void Llm::make_sampler() {
  const llama_vocab *vocab = llama_model_get_vocab(model_);
  if (smpl_) llama_sampler_free(smpl_);
  smpl_ = llama_sampler_chain_init(llama_sampler_chain_default_params());
  llama_sampler_chain_add(smpl_, llama_sampler_init_top_k(50));
  if (unloop_)
    llama_sampler_chain_add(smpl_, llama_sampler_init_penalties(llama_vocab_n_tokens(vocab), 256, 1.15f, 0.1f, 0.1f));
  else
    llama_sampler_chain_add(smpl_, llama_sampler_init_penalties(llama_vocab_n_tokens(vocab), 64, 1.1f, 0.0f, 0.0f));
  if (unloop_) {
    // DRY penalizes continuing any run of tokens that has appeared before.
    const char *breakers[] = {"\n", ":", "\"", "*"};
    llama_sampler_chain_add(smpl_, llama_sampler_init_dry(vocab, 1.6f, 1.75f, 2, 2048, breakers, 4));
  }
  llama_sampler_chain_add(smpl_, llama_sampler_init_top_p(0.95f, 1));
  if (cfg_.temperature <= 0) {
    llama_sampler_chain_add(smpl_, llama_sampler_init_greedy());
  } else {
    llama_sampler_chain_add(smpl_, llama_sampler_init_temp(cfg_.temperature));
    llama_sampler_chain_add(smpl_, llama_sampler_init_dist((uint32_t)std::time(nullptr)));
  }
}

void Llm::stop_warm() {
  std::lock_guard<std::mutex> l(mu_);
  has_warm_ = false;
  warm_stop_ = true;
  if (state_ == LlmState::Ready) cancel_ = true;
}

void Llm::generate(const std::string &system, const std::vector<Message> &history, bool tools, int budget,
                   int chat_tools, bool unloop, bool direct) {
  std::lock_guard<std::mutex> l(mu_);
  pending_unloop_ = unloop;
  pending_direct_ = direct;
  pending_system_ = system;
  pending_history_ = history;
  pending_tools_ = tools;
  pending_budget_ = budget;
  pending_chat_tools_ = chat_tools;
  has_gen_ = true;
  has_warm_ = false;
  warm_stop_ = true;
  cancel_ = false;
  eta_end_ = -1;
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
  {
    std::lock_guard<std::mutex> l(mu_);
    if (k == LlmEvent::Piece && !events_.empty() && events_.back().kind == LlmEvent::Piece) events_.back().text += t;
    else events_.push_back({k, std::move(t)});
  }
  if (wake_w_ >= 0) {
    char b = 1;
    if (write(wake_w_, &b, 1) < 0) return;
  }
}

void Llm::run() {
  for (;;) {
    std::unique_lock<std::mutex> l(mu_);
    auto todo = [this] { return quit_ || has_gen_ || has_warm_ || pending_unload_ || !pending_load_.empty(); };
    // While idle, keep a recent measure of how busy other programs are, so the next prompt need not wait for one.
    while (cores_ > 1 && !todo()) {
      if (cv_.wait_for(l, std::chrono::seconds(3), todo)) break;
      l.unlock();
      note_use(use_, cpu_use());
      l.lock();
    }
    cv_.wait(l, todo);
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
      CpuUse from = cpu_use();
      do_load(p, f);
      if (cores_ > 1) note_use(from, cpu_use());
    } else if (has_warm_) {
      has_warm_ = false;
      std::string sys = std::move(pending_system_);
      std::vector<Message> h = std::move(pending_history_);
      bool tools = pending_tools_;
      bool direct = pending_direct_;
      warming_ = true;
      warm_stop_ = false;
      l.unlock();
      do_warm(sys, tools, std::move(h), direct);
      warming_ = false;
      if (warmed_ && fresh_ && !warm_stop_) write_kept();
      warmed_ = fresh_ = false;
      if (model_ && repacked_) release_mapped_pages(loaded_path_);
      if (cores_ > 1) use_ = cpu_use();
    } else {
      std::string sys = std::move(pending_system_);
      std::vector<Message> h = std::move(pending_history_);
      bool tools = pending_tools_;
      int budget = pending_budget_;
      int chat_tools = pending_chat_tools_;
      unloop_ = pending_unloop_;
      bool direct = pending_direct_;
      has_gen_ = false;
      l.unlock();
      fresh_ = false;
      do_generate(sys, h, tools, budget, chat_tools, direct);
      if (model_ && repacked_) release_mapped_pages(loaded_path_);
      if (cores_ > 1) use_ = cpu_use();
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
  base_ = Snap();
  snap_ = Snap();
  other_ = Snap();
  turn_ = Snap();
  older_.clear();
  window_ = 0;
  keep_id_.clear();
  kept_.clear();
  keep_read_ = false;
  fresh_ = true;
  prompt_parts_.clear();
  prompt_toks_.clear();
  prompt_end_.clear();
  left_parts_.clear();
  left_toks_.clear();
  left_end_.clear();
  head_toks_.clear();
  head_n_ = 0;
  head_key_.clear();
  prompt_rate_ = gen_rate_ = typical_ = 0;
  cores_ = 0;
  others_ = others_at_ = 0;
  use_ = CpuUse();
}

static double now_s() {
  return std::chrono::duration<double>(std::chrono::steady_clock::now().time_since_epoch()).count();
}

void Llm::update_eta(int done, int limit) {
  double gen = gen_rate_ > 0 ? gen_rate_ : prompt_rate_ > 0 ? prompt_rate_ / 6 : 10;
  double pre = prompt_rate_ > 0 ? prompt_rate_ : gen * 8;
  double expect = typical_ > 0 ? typical_ : std::min(limit, 120);
  // Once a reply runs past the usual length, expect it to go on a while longer.
  double left = done < expect ? expect - done : std::max(20.0, done * 0.3);
  left = std::min(left, (double)std::max(0, limit - done));
  eta_end_ = now_s() + prompt_left_ / pre + left / gen;
}

int Llm::eta() const {
  double end = eta_end_;
  return end < 0 ? -1 : (int)std::ceil(std::max(0.0, end - now_s()));
}

static std::string piece_of(const llama_vocab *v, llama_token tok, bool special) {
  char buf[256];
  int n = llama_token_to_piece(v, tok, buf, sizeof buf, 0, special);
  if (n >= 0) return std::string(buf, n);
  std::string s(-n, '\0');
  llama_token_to_piece(v, tok, &s[0], (int)s.size(), 0, special);
  return s;
}

// Weights that were copied into a faster layout no longer need their file pages.
// Dropping those pages lowers resident memory. The pages still in use are read back on the next decode.
void release_mapped_pages(const std::string &path) {
  char resolved[4096];
  const char *want = realpath(path.c_str(), resolved) ? resolved : path.c_str();
#ifdef __linux__
  std::ifstream maps("/proc/self/maps");
  std::string line;
  while (std::getline(maps, line)) {
    unsigned long start = 0, end = 0, inode = 0;
    char perm[8] = {}, dev[32] = {};
    int at = 0;
    if (std::sscanf(line.c_str(), "%lx-%lx %7s %*s %31s %lu %n", &start, &end, perm, dev, &inode, &at) < 5 || end <= start)
      continue;
    const char *file = line.c_str() + at;
    while (*file == ' ') file++;
    if (!*file || (std::strcmp(file, want) && std::strcmp(file, path.c_str()))) continue;
    madvise(reinterpret_cast<void *>(start), end - start, MADV_DONTNEED);
  }
#elif defined(_WIN32)
  struct stat st {};
  if (stat(want, &st) != 0) return;
  const char *base = std::strrchr(want, '/');
  const char *base2 = std::strrchr(want, '\\');
  if (!base || (base2 && base2 > base)) base = base2;
  base = base ? base + 1 : want;
  SYSTEM_INFO info {};
  GetSystemInfo(&info);
  auto *at = static_cast<unsigned char *>(info.lpMinimumApplicationAddress);
  auto *limit = static_cast<unsigned char *>(info.lpMaximumApplicationAddress);
  while (at < limit) {
    MEMORY_BASIC_INFORMATION mem {};
    if (!VirtualQuery(at, &mem, sizeof mem)) break;
    if (mem.State == MEM_COMMIT && mem.Type == MEM_MAPPED) {
      wchar_t mapped[MAX_PATH];
      DWORD n = K32GetMappedFileNameW(GetCurrentProcess(), mem.BaseAddress, mapped, MAX_PATH);
      if (n) {
        const wchar_t *name = mapped + n;
        while (name > mapped && name[-1] != L'\\' && name[-1] != L'/') name--;
        wchar_t wide[MAX_PATH];
        int k = MultiByteToWideChar(CP_UTF8, 0, base, -1, wide, MAX_PATH);
        if (k > 0 && _wcsicmp(name, wide) == 0) DiscardVirtualMemory(mem.BaseAddress, mem.RegionSize);
      }
    }
    auto *next = static_cast<unsigned char *>(mem.BaseAddress) + mem.RegionSize;
    if (next <= at) break;
    at = next;
  }
#else
  (void)want;
#endif
}

// Two threads on one core share its math units, so extra ones only add waiting.
int model_threads(int wanted) {
  if (wanted > 0) return wanted;
  int logical = std::max(1, (int)std::thread::hardware_concurrency()), cores = 0;
#ifdef _WIN32
  DWORD bytes = 0;
  GetLogicalProcessorInformation(nullptr, &bytes);
  std::vector<SYSTEM_LOGICAL_PROCESSOR_INFORMATION> info(bytes / sizeof(SYSTEM_LOGICAL_PROCESSOR_INFORMATION));
  if (!info.empty() && GetLogicalProcessorInformation(info.data(), &bytes))
    for (auto &i : info) cores += i.Relationship == RelationProcessorCore;
#else
  std::set<std::string> seen;
  std::string line;
  for (int i = 0;; i++) {
    std::string dir = "/sys/devices/system/cpu/cpu" + std::to_string(i);
    if (access(dir.c_str(), F_OK) != 0) break;
    std::ifstream f(dir + "/topology/thread_siblings_list");
    if (std::getline(f, line)) seen.insert(line);
  }
  cores = (int)seen.size();
#endif
  if (cores <= 0) cores = logical;
  return std::max(1, std::min({8, cores, logical}));
}

CpuUse cpu_use() {
  CpuUse u;
#ifdef _WIN32
  FILETIME idle, kern, user, c, e, pk, pu;
  if (!GetSystemTimes(&idle, &kern, &user) || !GetProcessTimes(GetCurrentProcess(), &c, &e, &pk, &pu)) return u;
  auto s = [](const FILETIME &f) { return (double)(((uint64_t)f.dwHighDateTime << 32) | f.dwLowDateTime) / 1e7; };
  u.all = s(kern) + s(user) - s(idle);  // kernel time includes idle time
  u.own = s(pk) + s(pu);
#elif defined(__linux__)
  FILE *f = std::fopen("/proc/stat", "r");
  if (!f) return u;
  unsigned long long v[7] = {0};
  int got = std::fscanf(f, "cpu %llu %llu %llu %llu %llu %llu %llu", &v[0], &v[1], &v[2], &v[3], &v[4], &v[5], &v[6]);
  std::fclose(f);
  timespec own;
  long hz = sysconf(_SC_CLK_TCK);
  if (got < 7 || hz <= 0 || clock_gettime(CLOCK_PROCESS_CPUTIME_ID, &own) != 0) return u;
  u.all = (double)(v[0] + v[1] + v[2] + v[5] + v[6]) / hz;
  u.own = own.tv_sec + own.tv_nsec / 1e9;
#else
  return u;
#endif
  u.at = now_s();
  return u;
}

void Llm::note_use(const CpuUse &from, const CpuUse &to) {
  double o = to.others_since(from);
  if (o < 0) return;
  others_ = o;
  others_at_ = to.at;
  use_ = to;
}

// On x86 the copy only speeds up Q4_0. Other types answer at the same speed and prepare prompts as fast or
// faster straight from the file, which also loads at once and needs up to twice less memory.
bool repack_weights(const std::string &path) {
#if defined(__x86_64__) || defined(_M_X64)
  struct stat st;
  if (stat(path.c_str(), &st) != 0 || st.st_size < (2ll << 30)) return true;
  gguf_context *g = gguf_init_from_file(path.c_str(), {true, nullptr});
  if (!g) return true;
  int64_t k = gguf_find_key(g, "general.file_type");
  bool q4_0 = k < 0 || gguf_get_kv_type(g, k) != GGUF_TYPE_UINT32 || gguf_get_val_u32(g, k) == LLAMA_FTYPE_MOSTLY_Q4_0;
  gguf_free(g);
  return q4_0;
#else
  (void)path;
  return true;
#endif
}

std::string format_for(const llama_model *model, const std::string &path) {
  if (llama_model_chat_template(model, nullptr) || llama_model_chat_template(model, "tool_use")) return "";
  std::vector<std::string> names{path.substr(path.find_last_of('/') + 1)};
  for (const char *key : {"general.name", "general.basename", "general.source.url", "general.url"}) {
    char buf[512];
    if (llama_model_meta_val_str(model, key, buf, sizeof buf) > 0) names.push_back(buf);
  }
  llama_token t[2];
  bool chatml = llama_tokenize(llama_model_get_vocab(model), "<|im_start|>", 12, t, 2, false, true) == 1;
  return pick_format(names, chatml);
}

void Llm::do_load(const std::string &path, const std::string &format) {
  unload();
  auto fail = [&](const std::string &why) {
    unload();
    state_ = LlmState::Empty;
    emit(LlmEvent::Failed, why);
  };
  on_gpu_ = false;
  loaded_path_ = path;
  std::string note = choose_gpu(path, cfg_.threads);
  auto to_cpu = [&](llama_model_params &p) {
    p.n_gpu_layers = 0;
    p.devices = gpu_devices(0);
    gpu_failed(path);
    note = "The GPU could not load this model, so DAN switched to the CPU.";
  };
  llama_model_params mp = llama_model_default_params();
  mp.n_gpu_layers = gpu_layers_for(path);
  if (!mp.n_gpu_layers && gpu_auto()) set_gpu_layers(0);
  mp.devices = gpu_devices(mp.n_gpu_layers);
  mp.use_extra_bufts = repacked_ = repack_weights(path);
  try {
    model_ = llama_model_load_from_file(path.c_str(), mp);
  } catch (...) {
    model_ = nullptr;
  }
  if (!model_ && mp.n_gpu_layers) {
    to_cpu(mp);
    model_ = llama_model_load_from_file(path.c_str(), mp);
  }
  if (!model_) return fail("Could not load model: " + path);
  if (llama_model_has_encoder(model_)) return fail("Encoder-decoder models are not supported.");

  llama_context_params cp = llama_context_default_params();
  cp.n_ctx = std::min(cfg_.context, std::max(512, llama_model_n_ctx_train(model_)));
  cp.n_batch = 512;
  cp.n_ubatch = 512;
  // Sliding-window layers only need the window, plus one batch, not the full context.
  cp.swa_full = false;
  int th = model_threads(cfg_.threads);
  cp.n_threads = th;
  cp.n_threads_batch = th;
  tuner_ = ThreadTuner(mp.n_gpu_layers > 0 ? 1 : th);
  cp.abort_callback = [](void *d) {
    auto *l = static_cast<Llm *>(d);
    return (l->cancel_ || (l->warming_ && l->warm_stop_)) && !l->finish_step_;
  };
  cp.abort_callback_data = this;
  cp.offload_kqv = cp.op_offload = mp.n_gpu_layers > 0;
  // On the CPU several guessed tokens can be checked in one pass. Hybrid models need snapshots to undo wrong guesses.
  const int kGuess = 8;
  if (!mp.n_gpu_layers) cp.n_rs_seq = kGuess;
  // Older models such as Llama 2 7B need over 2 GB for a 4096-token chat. Halve that with 8-bit entries.
  const ggml_type kv_type = cp.type_k;
  double kv = 4.0 * cp.n_ctx * llama_model_n_layer(model_) * llama_model_n_embd(model_) *
              llama_model_n_head_kv(model_) / std::max(1, llama_model_n_head(model_));
  if (!mp.n_gpu_layers && kv > 1e9) cp.type_k = cp.type_v = GGML_TYPE_Q8_0;
  try {
    ctx_ = llama_init_from_model(model_, cp);
  } catch (...) {
    ctx_ = nullptr;
  }
  if (!ctx_ && cp.type_k != kv_type) {
    cp.type_k = cp.type_v = kv_type;
    ctx_ = llama_init_from_model(model_, cp);
  }
  if (!ctx_ && mp.n_gpu_layers) {
    llama_model_free(model_);
    to_cpu(mp);
    cp.offload_kqv = cp.op_offload = false;
    cp.n_rs_seq = kGuess;
    model_ = llama_model_load_from_file(path.c_str(), mp);
    if (!model_) return fail("Could not load model: " + path);
    ctx_ = llama_init_from_model(model_, cp);
  }
  if (!ctx_) return fail("Could not create a context for: " + path);

  const llama_vocab *vocab = llama_model_get_vocab(model_);
  batch_ = llama_batch_ext_init(ctx_);
  hybrid_ = llama_model_is_hybrid(model_) || llama_model_is_recurrent(model_);
  guess_max_ = mp.n_gpu_layers > 0 ? 0 : hybrid_ ? std::min(kGuess, (int)llama_n_rs_seq(ctx_)) : kGuess;
  single_ = 0;

  auto tmpl = [&](const char *name) {
    const char *t = llama_model_chat_template(model_, name);
    return std::string(t ? t : "");
  };
  auto tok_text = [&](llama_token t) { return t == LLAMA_TOKEN_NULL ? std::string() : piece_of(vocab, t, true); };
  std::string src = tmpl(nullptr), tool_src = tmpl("tool_use"), fmt = format;
  if (fmt.empty() || fmt == "auto")
    fmt = format_for(model_, path);
  chat_.reset(new ChatTemplate(src, tool_src, tok_text(llama_vocab_bos(vocab)), tok_text(llama_vocab_eos(vocab)), fmt));

  on_gpu_ = mp.n_gpu_layers > 0;
  cores_ = on_gpu_ ? 0 : th;
  struct stat st {};
  if (!keep_file_.empty() && stat(path.c_str(), &st) == 0) {
    char desc[256] = {0};
    llama_model_desc(model_, desc, sizeof desc);
    keep_id_ = path + "|" + std::to_string((long long)st.st_size) + "|" + std::to_string((long long)st.st_mtime) + "|" + desc + "|" +
               std::to_string(llama_n_ctx(ctx_)) + "|" + llama_version() + "|" + std::to_string(LLAMA_STATE_SEQ_VERSION) + "|" +
               llama_print_system_info() + "|" + (on_gpu_ ? gpu_name() : "cpu") + "|" + std::to_string((int)cp.type_k);
  }
  {
    std::lock_guard<std::mutex> l(mu_);
    gpu_note_ = note;
  }
  state_ = LlmState::Ready;
  emit(LlmEvent::Loaded, chat_->format());
}

std::string Llm::take_gpu_note() {
  std::lock_guard<std::mutex> l(mu_);
  std::string n;
  n.swap(gpu_note_);
  return n;
}

bool Llm::decode(const int32_t *toks, int n, int pos) {
  int nb = (int)llama_n_batch(ctx_);
  // Prompts pick their own thread count. The batches stay the same, so the results do too.
  bool adapt = cores_ > 1 && n >= 64;
  if (cores_ > 1 && n >= 2 && n < 64) {
    // Short prompts only give way to busy programs. Otherwise the reply tuner keeps its own choice.
    note_use(use_, cpu_use());
    if (prompt_threads(cores_, (int)std::thread::hardware_concurrency(), others_) < cores_) adapt = true;
  }
  struct Restore {
    Llm *l;
    bool fewer = false;
    ~Restore() {
      if (!l) return;
      l->tuner_.start(fewer);
      llama_set_n_threads(l->ctx_, l->tuner_.threads(), l->tuner_.threads());
    }
  } restore{adapt ? this : nullptr};
  CpuUse mark;
  if (adapt) {
    mark = cpu_use();
    note_use(use_, mark);
    if (others_at_ == 0 && n >= 256 && mark.at > 0) {
      std::this_thread::sleep_for(std::chrono::milliseconds(200));
      CpuUse later = cpu_use();
      note_use(mark, later);
      mark = later;
    }
  }
  for (int off = 0; off < n; off += nb) {
    int cnt = std::min(nb, n - off);
    llama_batch_ext_clear(batch_);
    for (int i = 0; i < cnt; i++) {
      int idx = llama_batch_ext_add_token(batch_, 0, toks[off + i]);
      llama_pos p = pos + off + i;
      llama_batch_ext_set_pos(batch_, idx, &p);
    }
    llama_batch_ext_set_output_logits(batch_, cnt - 1, true);
    // A hybrid model cannot drop a half-finished token, and copying its state after every token slows long
    // replies. Esc waits for the token instead.
    finish_step_ = hybrid_ && cnt == 1;
    if (adapt) {
      int th = prompt_threads(cores_, (int)std::thread::hardware_concurrency(), others_);
      restore.fewer = th < cores_;
      llama_set_n_threads(ctx_, th, th);
    }
    double t0 = now_s();
    try {
      if (llama_process(ctx_, LLAMA_PROCESS_TYPE_DECODE, batch_) != 0) return false;
    } catch (...) {
      return false;
    }
    cached_.insert(cached_.end(), toks + off, toks + off + cnt);
    if (adapt) {
      CpuUse now = cpu_use();
      if (now.others_since(mark) >= 0) note_use(mark, now), mark = now;
    }
    if (hybrid_ && cnt > 1) checkpoint(roll_);
    double dt = now_s() - t0;
    if (cnt == 1 && dt > 0) single_ = single_ > 0 ? single_ * 0.8 + dt * 0.2 : dt;
    if (cnt == 1 && tuner_.token(dt)) llama_set_n_threads(ctx_, tuner_.threads(), tuner_.threads());
    if (cnt >= 32 && dt > 0) prompt_rate_ = prompt_rate_ > 0 ? prompt_rate_ * 0.7 + cnt / dt * 0.3 : cnt / dt;
    if (prompt_left_ > 0) {
      prompt_left_ = std::max(0, prompt_left_ - cnt);
      update_eta(0, cfg_.max_tokens);
    }
  }
  return true;
}

bool Llm::decode_each(const int32_t *toks, int n, int pos) {
  llama_batch_ext_clear(batch_);
  for (int i = 0; i < n; i++) {
    int idx = llama_batch_ext_add_token(batch_, 0, toks[i]);
    llama_pos p = pos + i;
    llama_batch_ext_set_pos(batch_, idx, &p);
    llama_batch_ext_set_output_logits(batch_, idx, true);
  }
  finish_step_ = true;  // a few tokens at most, and the cache stays whole
  try {
    return llama_process(ctx_, LLAMA_PROCESS_TYPE_DECODE, batch_) == 0;
  } catch (...) {
    return false;
  }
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

static std::vector<llama_token> tokenize_prompt(const llama_vocab *v, const std::vector<PromptPart> &parts,
                                                std::vector<size_t> *end = nullptr) {
  std::vector<llama_token> out;
  if (end) end->clear();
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
    if (end) end->push_back(out.size());
  }
  return out;
}

// Each prompt part is tokenized on its own, so an unchanged start can keep its tokens.
static std::vector<llama_token> tokenize_prompt_reuse(const llama_vocab *v, const std::vector<PromptPart> &parts,
                                                      const std::vector<PromptPart> &prev,
                                                      const std::vector<int32_t> &prev_toks,
                                                      const std::vector<size_t> &prev_end, std::vector<size_t> &end) {
  size_t same = 0;
  while (same < parts.size() && same < prev.size() && same < prev_end.size() && parts[same].input == prev[same].input &&
         parts[same].text == prev[same].text)
    same++;
  if (!same || prev_end[same - 1] > prev_toks.size()) return tokenize_prompt(v, parts, &end);
  std::vector<llama_token> out(prev_toks.begin(), prev_toks.begin() + (long)prev_end[same - 1]);
  end.assign(prev_end.begin(), prev_end.begin() + (long)same);
  for (size_t i = same; i < parts.size(); i++) {
    tokenize(v, parts[i].text, !parts[i].input, out);
    end.push_back(out.size());
  }
  return out;
}

static const char kKeepMagic[8] = "DANPC01";
static const uint64_t kKeepMax = 384ull << 20;
static uint64_t keep_sum(const void *d, size_t n, uint64_t h) {
  const uint8_t *p = (const uint8_t *)d;
  size_t i = 0;
  for (; i + 8 <= n; i += 8) {
    uint64_t w;
    std::memcpy(&w, p + i, 8);
    h = (h ^ w) * 0x9E3779B97F4A7C15ull;
    h ^= h >> 29;
  }
  for (; i < n; i++) h = (h ^ p[i]) * 0x100000001B3ull;
  return h;
}

void Llm::drop_prompt() {
  std::lock_guard<std::mutex> l(keep_mu_);
  drops_++;
  if (!keep_file_.empty()) std::remove(keep_file_.c_str());
}

void Llm::read_kept() {
  if (keep_read_ || keep_id_.empty()) return;
  keep_read_ = true;
  FILE *f = std::fopen(keep_file_.c_str(), "rb");
  if (!f) return;
  struct stat st {};
  uint64_t left = stat(keep_file_.c_str(), &st) == 0 ? (uint64_t)st.st_size : 0;
  auto get = [&](void *d, uint64_t n) {
    if (n > left || std::fread(d, 1, n, f) != n) return false;
    left -= n;
    return true;
  };
  char magic[8];
  uint32_t idn = 0, count = 0;
  bool ok = get(magic, 8) && !std::memcmp(magic, kKeepMagic, 8) && get(&idn, 4) && idn == keep_id_.size();
  if (ok) {
    std::string id(idn, '\0');
    ok = get(&id[0], idn) && id == keep_id_ && get(&count, 4) && count >= 1 && count <= 2;
  }
  Snap got[2];
  for (uint32_t i = 0; ok && i < count; i++) {
    uint32_t nt = 0;
    uint64_t nb = 0, sum = 0;
    ok = get(&nt, 4) && get(&nb, 8) && get(&sum, 8) && nt > 0 && nt < llama_n_ctx(ctx_) && nb > 0 && nb <= kKeepMax && nb <= left;
    if (!ok) break;
    got[i].toks.resize(nt);
    got[i].data.resize(nb);
    ok = get(got[i].toks.data(), nt * 4ull) && get(got[i].data.data(), nb) &&
         sum == keep_sum(got[i].data.data(), nb, keep_sum(got[i].toks.data(), nt * 4ull, 1));
  }
  std::fclose(f);
  if (!ok) return;
  kept_ = got[0].toks;
  snap_ = std::move(got[0]);
  if (count == 2) base_ = std::move(got[1]);
}

void Llm::write_kept() {
  if (keep_id_.empty() || !ctx_ || !keep_read_) return;
  if (cancel_) return;
  Snap now;
  const Snap *main = nullptr, *head = nullptr;
  if (hybrid_) {
    main = snap_.toks.empty() ? &base_ : &snap_;
    if (main == &snap_ && (cached_.size() < snap_.toks.size() || !std::equal(snap_.toks.begin(), snap_.toks.end(), cached_.begin())))
      main = &base_;
    if (main != &base_ && !base_.toks.empty() && base_.data.size() + main->data.size() <= kKeepMax) head = &base_;
  } else {
    if (cached_.size() < 64) return;
    if (cached_.size() <= kept_.size() && std::equal(cached_.begin(), cached_.end(), kept_.begin())) return;
    if (llama_state_seq_get_size(ctx_, 0) > kKeepMax) return;
    checkpoint(now);
    main = &now;
  }
  if (main->toks.size() < 64 || main->data.empty() || main->toks == kept_) return;
  uint64_t total = main->data.size() + (head ? head->data.size() : 0);
  if (total > kKeepMax) return;
  struct statvfs v;
  std::string dir = keep_file_.substr(0, keep_file_.find_last_of('/'));
  if (statvfs(dir.c_str(), &v) == 0 && (uint64_t)v.f_bavail * v.f_frsize < total + (1ull << 30)) return;
  std::lock_guard<std::mutex> l(keep_mu_);
  if (drops_ != warm_drops_) return;
  std::string tmp = keep_file_ + "." + std::to_string((long long)getpid()) + ".tmp";
  FILE *f = std::fopen(tmp.c_str(), "wb");
  if (!f) return;
  chmod(tmp.c_str(), 0600);
  bool ok = true;
  auto put = [&](const void *d, size_t n) { ok = ok && std::fwrite(d, 1, n, f) == n; };
  uint32_t idn = (uint32_t)keep_id_.size(), count = head ? 2 : 1;
  put(kKeepMagic, 8), put(&idn, 4), put(keep_id_.data(), idn), put(&count, 4);
  for (const Snap *s : {main, head}) {
    if (!s) continue;
    uint32_t nt = (uint32_t)s->toks.size();
    uint64_t nb = s->data.size(), sum = keep_sum(s->data.data(), nb, keep_sum(s->toks.data(), nt * 4ull, 1));
    put(&nt, 4), put(&nb, 8), put(&sum, 8), put(s->toks.data(), nt * 4ull), put(s->data.data(), nb);
  }
  ok = std::fclose(f) == 0 && ok;
  if (ok && std::rename(tmp.c_str(), keep_file_.c_str()) == 0) kept_ = main->toks;
  else std::remove(tmp.c_str());
}

void Llm::do_warm(const std::string &system, bool tools, std::vector<Message> history, bool direct) {
  if (!ctx_) return;
  warm_drops_ = drops_;
  read_kept();
  const llama_vocab *vocab = llama_model_get_vocab(model_);
  bool earlier = false;
  for (auto &m : history) earlier |= m.role == Role::User && !m.text.empty();
  if (earlier) {
    // Prepare everything before the user's next message.
    history.push_back({Role::User, "A", 0, ""});
    do_generate(system, history, tools, 0, 0, direct);
    return;
  }
  Message a{Role::User, "A", 0, ""}, b{Role::User, "z", 0, ""};
  auto pa = tokenize_prompt(vocab, chat_->render(system, {&a}, tools, cfg_.think && !direct));
  auto pb = tokenize_prompt(vocab, chat_->render(system, {&b}, tools, cfg_.think && !direct));
  size_t n = 0;
  while (n < pa.size() && n < pb.size() && pa[n] == pb[n]) n++;
  if (n < 64 || (int)n > (int)llama_n_ctx(ctx_) / 2) return;
  n--;
  if (cached_.size() >= n && std::equal(pa.begin(), pa.begin() + n, cached_.begin())) return;
  llama_memory_t mem = llama_get_memory(ctx_);
  if (!hybrid_ && cached_.empty() && !snap_.data.empty()) {
    if (llama_state_seq_set_data(ctx_, snap_.data.data(), snap_.data.size(), 0) > 0) cached_ = snap_.toks;
    else llama_memory_clear(mem, true);
    snap_ = Snap();
    if (cached_.size() >= n && std::equal(pa.begin(), pa.begin() + n, cached_.begin())) return;
  }
  if (cached_.empty()) {
    const Snap *best = nullptr;
    for (const Snap *s : {&snap_, &base_})
      if (!s->data.empty() && s->toks.size() <= n && (!best || s->toks.size() > best->toks.size()) &&
          std::equal(s->toks.begin(), s->toks.end(), pa.begin()))
        best = s;
    if (best) {
      if (llama_state_seq_set_data(ctx_, best->data.data(), best->data.size(), 0) > 0) cached_ = best->toks;
      else llama_memory_clear(mem, true);
      if (best == &snap_ && cached_.size() == n && base_.toks.empty()) std::swap(base_, snap_);
      if (cached_.size() == n) return;
    }
  }
  if (hybrid_ && base_.toks.size() == n && std::equal(base_.toks.begin(), base_.toks.end(), pa.begin())) return;
  size_t common = 0;
  while (common < cached_.size() && common < n && cached_[common] == pa[common]) common++;
  if (common && !rewind(common)) common = 0;
  if (!common) llama_memory_clear(mem, true);
  cached_.resize(common);
  if (!decode(pa.data() + common, (int)(n - common), (int)common)) {
    llama_memory_clear(mem, true);
    cached_.clear();
    return;
  }
  if (hybrid_) checkpoint(base_);
  warmed_ = true;
}

// Keeps the first n tokens of the chat, or returns false when they have to be read again.
bool Llm::rewind(size_t n) {
  llama_memory_t mem = llama_get_memory(ctx_);
  // Snapshots for guessed tokens are only used while a reply is written.
  if (hybrid_ && guess_max_ > 0 && n < cached_.size()) return false;
  // Sliding-window layers reuse old slots, and seq_rm reports success even when tokens they still need are gone.
  llama_pos window = llama_model_n_swa(model_), first = llama_memory_seq_pos_min(mem, 0);
  if (!hybrid_ && window > 0 && first > std::max(0, (llama_pos)n - window)) return false;
  return llama_memory_seq_rm(mem, 0, (llama_pos)n, -1);
}

void Llm::checkpoint(Snap &s) {
  s.data.resize(llama_state_seq_get_size(ctx_, 0));
  s.data.resize(llama_state_seq_get_data(ctx_, s.data.data(), s.data.size(), 0));
  s.toks = cached_;
}

void Llm::do_generate(const std::string &system, const std::vector<Message> &history, bool tools, int reply_budget,
                      int chat_tools, bool direct) {
  read_kept();
  const llama_vocab *vocab = llama_model_get_vocab(model_);
  int n_ctx = (int)llama_n_ctx(ctx_);
  bool think = cfg_.think && !direct;
  int limit = std::min(think ? cfg_.max_tokens * 2 : cfg_.max_tokens, n_ctx / 2);
  // File writes carry their whole content in the reply, so they get a larger budget.
  int write_limit = tools ? std::max(limit, std::min(2048, n_ctx / 2)) : limit;
  if (reply_budget > 0) {
    limit = std::min(reply_budget, n_ctx / 2);
    write_limit = std::max(write_limit, limit);
  }
  // A chat reply over its limit gets extra room to finish its sentence instead of stopping mid-word.
  int overrun = reply_budget > 0 ? 0 : std::max(0, std::min(limit * 2, n_ctx / 2) - limit);
  if (!warming_) truncated_ = false;
  int budget = n_ctx - std::max(limit, std::min(write_limit, n_ctx / 4));

  std::vector<const Message *> turns;
  for (auto &m : history)
    if (m.role != Role::Notice && !m.text.empty()) turns.push_back(&m);
  // The latest request and the actions that follow it stay together.
  size_t request = turns.size();
  while (request > 0 && turns[request - 1]->role != Role::User) request--;
  request = request ? request - 1 : 0;
  // Offer one-off tools inside the latest request when the model allows it, so the chat is not read again.
  Message offered;
  const Message *asked = turns.empty() ? nullptr : turns[request];
  if (tools && chat_tools && asked && asked->role == Role::User) {
    std::string late = chat_->late_tools(chat_tools);
    if (!late.empty()) {
      offered = *asked;
      offered.text += late;
      turns[request] = &offered;
      chat_tools = 0;
    }
  }

  // Keep the most recent turns that fit in the context window.
  // The window start stays put between turns and then jumps ahead, so the cache stays valid.
  bool same = window_ < turns.size() && (turns[window_] == &offered ? asked : turns[window_])->text == window_text_;
  size_t start = same && turns.size() - window_ <= 40 ? window_ : 0;
  if (turns.size() - start > 40) start = turns.size() - 20;
  start = std::min(start, request);
  std::vector<Message> shortened;
  std::vector<llama_token> prompt;
  std::string tail_text;
  size_t mark = 0;  // tokens before the newest conversation text
  size_t head_n = 0;  // tokens before the first conversation turn
  bool trimmed = false;
  for (;;) {
    while (start < request && turns[start]->role != Role::User) start++;
    std::vector<const Message *> window(turns.begin() + start, turns.end());
    auto parts = chat_->render(system, window, tools, think, chat_tools);
    std::vector<size_t> ends;
    auto shared = [&](const std::vector<PromptPart> &saved) {
      size_t n = 0;
      while (n < parts.size() && n < saved.size() && parts[n].input == saved[n].input && parts[n].text == saved[n].text) n++;
      return n;
    };
    // Reopening the previous chat can reuse its tokens when its messages have not changed.
    if (shared(left_parts_) > shared(prompt_parts_)) {
      prompt_parts_.swap(left_parts_);
      prompt_toks_.swap(left_toks_);
      prompt_end_.swap(left_end_);
    } else if (prompt_parts_.size() > shared(prompt_parts_) + 2) {
      // A different chat replaced this prompt. Keep the old tokens for when that chat is opened again.
      left_parts_ = prompt_parts_;
      left_toks_ = prompt_toks_;
      left_end_ = prompt_end_;
    }
    prompt = tokenize_prompt_reuse(vocab, parts, prompt_parts_, prompt_toks_, prompt_end_, ends);
    prompt_parts_ = parts;
    prompt_toks_ = prompt;
    prompt_end_.swap(ends);
    mark = 0;
    if (hybrid_) {
      size_t last = parts.size();
      while (last > 0 && !parts[last - 1].input) last--;
      if (last > 1 && last - 1 <= prompt_end_.size()) mark = prompt_end_[last - 2];
    }
    tail_text.clear();
    for (auto &p : parts) tail_text += p.text;
    if (tail_text.size() > 64) tail_text.erase(0, tail_text.size() - 64);
    int target = trimmed && start + 6 < request ? budget * 3 / 4 : budget;
    if ((int)prompt.size() > budget && start == request && shortened.empty() && turns.size() > request + 1) {
      // Shorten earlier action output rather than dropping the request.
      shortened.reserve(turns.size() - request);
      for (size_t i = request + 1; i < turns.size(); i++) {
        Message m = *turns[i];
        bool latest = i + 1 == turns.size();
        size_t keep = latest ? 1600 : 400;
        if (m.role == Role::Tool && m.text.size() > keep) {
          size_t half = keep / 2;
          m.text = m.text.substr(0, half) + "\n...\n" + m.text.substr(m.text.size() - half);
        } else if (m.role == Role::Assistant && m.text.size() > 800) {
          size_t c = m.text.find("<parameter=content>");
          size_t e = c == std::string::npos ? c : m.text.find("</parameter>", c);
          if (e != std::string::npos && e - c > 300) m.text.replace(c + 19, e - c - 19, "\n(content omitted)\n");
          else if (c == std::string::npos) {
            size_t th = m.text.find("</think>");
            if (th != std::string::npos) m.text.erase(0, th + 8);
          }
        }
        shortened.push_back(std::move(m));
        turns[i] = &shortened.back();
      }
      continue;
    }
    if ((int)prompt.size() > budget && start == request && !shortened.empty() && turns.size() > request + 3) {
      // Drop the oldest action and its result, keeping the request.
      size_t drop = turns[request + 1]->role == Role::Assistant && turns[request + 2]->role == Role::Tool ? 2 : 1;
      turns.erase(turns.begin() + request + 1, turns.begin() + request + 1 + drop);
      continue;
    }
    if ((int)prompt.size() <= target || start >= request) {
      if (warming_ && !window.empty()) {
        Message probe{Role::User, "z", 0, ""};
        window.back() = &probe;
        auto other = tokenize_prompt(vocab, chat_->render(system, window, tools, think, chat_tools));
        size_t same_n = 0;
        while (same_n < other.size() && same_n < prompt.size() && other[same_n] == prompt[same_n]) same_n++;
        mark = same_n ? same_n - 1 : 0;
        window.back() = turns.back();
      }
      if (hybrid_ && !window.empty()) {
        std::string key = system + (tools ? "|t" : "|n") + (think ? "|k" : "|p") + "|" + std::to_string(chat_tools);
        if (head_n_ && head_key_ == key && head_toks_.size() == head_n_ && prompt.size() >= head_n_ &&
            std::equal(head_toks_.begin(), head_toks_.end(), prompt.begin())) {
          head_n = head_n_;
        } else {
          // Locate the end of the shared system prompt by rendering a different first turn.
          Message probe{Role::User, window[0]->text == "z" ? "A" : "z", 0, ""};
          auto other = tokenize_prompt(vocab, chat_->render(system, {&probe}, tools, think, chat_tools));
          while (head_n < other.size() && head_n < prompt.size() && other[head_n] == prompt[head_n]) head_n++;
          if (head_n) head_n--;
          head_n_ = head_n;
          head_key_ = key;
          head_toks_.assign(prompt.begin(), prompt.begin() + (long)head_n);
        }
      }
      break;
    }
    trimmed = true;
    start++;
  }
  if (!turns.empty() && (same || start > 0 || window_ == 0)) {
    window_ = start;
    window_text_ = (turns[start] == &offered ? asked : turns[start])->text;
  }
  roll_ = Snap();
  if (warming_ && (mark < 64 || mark >= prompt.size() || (int)prompt.size() > n_ctx - 32)) return;
  if (warming_ && cached_.size() >= mark && std::equal(prompt.begin(), prompt.begin() + mark, cached_.begin())) return;
  if (prompt.empty() || (int)prompt.size() > n_ctx - 32) {
    state_ = LlmState::Ready;
    emit(LlmEvent::Done, "That message is too long for the model's context window.");
    return;
  }

  if (hybrid_ && base_.toks.empty() && head_n && snap_.toks.size() == head_n && std::equal(snap_.toks.begin(), snap_.toks.end(), prompt.begin()))
    std::swap(base_, snap_);
  if (!hybrid_ && cached_.empty() && !snap_.data.empty()) {
    size_t n = 0;
    while (n < snap_.toks.size() && n < prompt.size() && snap_.toks[n] == prompt[n]) n++;
    if (n >= 64) {
      if (llama_state_seq_set_data(ctx_, snap_.data.data(), snap_.data.size(), 0) > 0) cached_ = snap_.toks;
      else llama_memory_clear(llama_get_memory(ctx_), true);
    }
    snap_ = Snap();
  }
  size_t common = 0;
  while (common < cached_.size() && common < prompt.size() && cached_[common] == prompt[common]) common++;
  if (common == prompt.size()) common--;
  llama_memory_t mem = llama_get_memory(ctx_);
  bool reset = cached_.empty();
  if (common < cached_.size() && !rewind(common)) reset = true;
  if (reset) {
    llama_memory_clear(mem, true);
    common = 0;
    const Snap *best = nullptr;
    std::vector<const Snap *> saved{&snap_, &turn_, &other_, &base_};
    for (auto &s : older_) saved.push_back(&s);
    for (const Snap *s : saved)
      if (!s->data.empty() && s->toks.size() < prompt.size() && (!best || s->toks.size() > best->toks.size()) &&
          std::equal(s->toks.begin(), s->toks.end(), prompt.begin()))
        best = s;
    if (best) {
      if (llama_state_seq_set_data(ctx_, best->data.data(), best->data.size(), 0) > 0) {
        cached_ = best->toks;
        common = cached_.size();
      } else {
        llama_memory_clear(mem, true);
      }
    }
  }
  cached_.resize(common);
  if (!hybrid_) snap_ = Snap();
  make_sampler();
  // Lets the anti-loop penalties see recent replies, so they are not copied.
  if (unloop_ && !warming_)
    for (size_t i = prompt.size() > 2048 ? prompt.size() - 2048 : 0; i < prompt.size(); i++) llama_sampler_accept(smpl_, prompt[i]);

  auto fail = [&] {
    if (cancel_ || (warming_ && warm_stop_)) {
      // The stopped batch is not in cached_. Keep the batches that finished so the next reply
      // can reuse this prompt. Hybrid models cannot always drop a partial batch, so restore the
      // rollback snapshot of the finished tokens. If that snapshot is missing, restore the latest
      // matching checkpoint and decode the finished tokens again.
      auto matched = [&] {
        return !cached_.empty() && llama_memory_seq_pos_max(mem, 0) == (llama_pos)cached_.size() - 1;
      };
      bool keep = matched();
      if (!keep && !cached_.empty() && llama_memory_seq_pos_max(mem, 0) >= (llama_pos)cached_.size() &&
          llama_memory_seq_rm(mem, 0, (llama_pos)cached_.size(), -1))
        keep = matched();
      if (!keep && hybrid_ && !cached_.empty() && roll_.toks == cached_ && !roll_.data.empty()) {
        if (llama_state_seq_set_data(ctx_, roll_.data.data(), roll_.data.size(), 0) > 0) keep = matched();
        else llama_memory_clear(mem, true);
      }
      if (!keep && !cached_.empty()) {
        std::vector<llama_token> finished = cached_;
        const Snap *best = nullptr;
        std::vector<const Snap *> saved{&snap_, &turn_, &other_, &base_};
        for (auto &s : older_) saved.push_back(&s);
        for (const Snap *s : saved)
          if (!s->data.empty() && s->toks.size() <= finished.size() && (!best || s->toks.size() > best->toks.size()) &&
              std::equal(s->toks.begin(), s->toks.end(), finished.begin()))
            best = s;
        if (best && llama_state_seq_set_data(ctx_, best->data.data(), best->data.size(), 0) > 0) {
          cached_ = best->toks;
          keep = cached_.size() == finished.size();
          if (!keep) {
            bool held = cancel_.exchange(false);
            keep = decode(finished.data() + cached_.size(), (int)(finished.size() - cached_.size()), (int)cached_.size());
            if (held) cancel_ = true;
          }
          keep = keep && matched() && cached_.size() == finished.size();
        }
      }
      if (!keep) {
        llama_memory_clear(mem, true);
        cached_.clear();
      }
      prompt_left_ = 0;
      roll_ = Snap();
      if (warming_) return;
      state_ = LlmState::Ready;
      emit(LlmEvent::Done, "");
      return;
    }
    if (on_gpu_ && !cancel_ && !(warming_ && warm_stop_)) {
      gpu_failed(loaded_path_);
      gpu_failure_ = true;
      if (!warming_) {
        llama_memory_clear(mem, true);
        cached_.clear();
        prompt_left_ = 0;
        state_ = LlmState::Ready;
        emit(LlmEvent::Done, "The GPU failed, so DAN is switching to the CPU. Try again in a moment.");
        return;
      }
    }
    llama_memory_clear(mem, true);
    cached_.clear();
    prompt_left_ = 0;
    if (warming_) return;
    state_ = LlmState::Ready;
    emit(LlmEvent::Done, cancel_ ? "" : "Inference failed.");
  };

  prompt_left_ = (int)(prompt.size() - common);
  update_eta(0, limit);
  if (head_n >= 64 && head_n < prompt.size() &&
      (base_.toks.size() != head_n || !std::equal(base_.toks.begin(), base_.toks.end(), prompt.begin())) &&
      head_n >= common) {
    if (!decode(prompt.data() + common, (int)(head_n - common), (int)common)) return fail();
    common = head_n;
    checkpoint(base_);
  }
  if (hybrid_ && mark > common && mark < prompt.size()) {
    if (!decode(prompt.data() + common, (int)(mark - common), (int)common)) return fail();
    common = mark;
    // Keep the other conversation's checkpoint when switching between chat and tasks.
    bool continues = !snap_.toks.empty() && snap_.toks.size() <= mark &&
                     std::equal(snap_.toks.begin(), snap_.toks.end(), prompt.begin());
    bool acting = !warming_ && request + 1 < turns.size();
    // Some templates rewrite this request's tool calls once the next request arrives. Keep the
    // checkpoint from before them so that request does not read the whole chat again.
    if (acting && continues && snap_.toks.size() < mark &&
        (turn_.toks.empty() || turn_.toks.size() > snap_.toks.size() ||
         !std::equal(turn_.toks.begin(), turn_.toks.end(), snap_.toks.begin())))
      std::swap(turn_, snap_);
    bool resumed = !continues && !turn_.toks.empty() && common >= turn_.toks.size() &&
                   std::equal(turn_.toks.begin(), turn_.toks.end(), prompt.begin());
    auto starts = [](const std::vector<int32_t> &a, const std::vector<int32_t> &b) {
      return !a.empty() && a.size() <= b.size() && std::equal(a.begin(), a.end(), b.begin());
    };
    if (!continues && !resumed && !snap_.toks.empty()) {
      // A few side prompts or other chats in between should not push out the chat being returned to.
      if (!other_.toks.empty() && !starts(other_.toks, prompt)) older_.push_back(std::move(other_));
      other_ = std::move(snap_);
    }
    size_t held = 0;
    for (size_t i = older_.size(); i-- > 0;) {
      held += older_[i].data.size();
      if (starts(older_[i].toks, prompt) || older_.size() - i > 3 || held > (128u << 20))
        older_.erase(older_.begin() + (long)i);
    }
    if (!acting) turn_ = Snap();
    checkpoint(snap_);
  }
  if (warming_) {
    if (mark > common && !decode(prompt.data() + common, (int)(mark - common), (int)common)) return fail();
    prompt_left_ = 0;
    roll_ = Snap();
    warmed_ = true;
    return;
  }
  if (!decode(prompt.data() + common, (int)(prompt.size() - common), (int)common)) return fail();

  // Some templates open a reasoning block in the prompt itself.
  size_t open = tail_text.rfind("<think>");
  bool thinking = open != std::string::npos && tail_text.find("</think>", open) == std::string::npos;
  if (thinking) emit(LlmEvent::Piece, "<think>");

  std::string tail, seen;
  StopFilter stop(chat_->stops());
  prompt_left_ = 0;
  update_eta(0, limit);
  double g0 = now_s(), eta_at = g0;
  int i = 0;
  TokenGuess guess(guess_max_);
  std::vector<llama_token> pass;  // the token being decoded, then guesses after it
  int at = 0;                     // index in `pass` of the next guessed token
  double took = 0;
  auto settle = [&](bool whole) {
    if (pass.empty()) return true;
    int kept = at - 1, tried = (int)pass.size() - 1;
    if (whole) guess.result(tried, kept, took, single_);
    pass.clear();
    if (kept == tried) return true;
    cached_.resize(cached_.size() - (tried - kept));
    return llama_memory_seq_rm(mem, 0, (llama_pos)cached_.size(), -1);
  };
  bool finished = false;  // the model or a stop word ended the reply
  bool calling = false;   // an action is being written, which must not be ended at a full stop
  for (; i < limit + overrun && !cancel_ && (int)cached_.size() < n_ctx - 1; i++) {
    double now = now_s();
    if (i > 0 && (i % 8 == 0 || now - eta_at > 1)) {
      if (now > g0) gen_rate_ = i / (now - g0);
      update_eta(i, limit);
      eta_at = now;
    }
    llama_token tok = llama_sampler_sample(smpl_, ctx_, pass.empty() ? -1 : at - 1);
    if (!pass.empty()) {
      if (at < (int)pass.size() && pass[at] == tok) at++;
      else if (!settle(true)) return fail();
    }
    if (llama_vocab_is_eog(vocab, tok)) {
      finished = true;
      break;
    }
    std::string piece = piece_of(vocab, tok, false);
    if (piece.empty()) {
      // Some models mark tool-call and reasoning tags as control tokens.
      std::string s = piece_of(vocab, tok, true);
      if (s.find("tool_call") != std::string::npos || s.find("think") != std::string::npos || s.compare(0, 5, "<|im_") == 0)
        piece = s;
    }
    if (!piece.empty()) piece = stop.feed(piece);
    if (!piece.empty()) {
      if (limit < write_limit) {
        seen += piece;
        if (seen.size() > 256) seen.erase(0, seen.size() - 256);
        for (const char *w : {"write_file", "append_file", "edit_file"}) {
          std::string n = w;
          if (seen.find("<function=" + n + ">") != std::string::npos || seen.find(n + "(") != std::string::npos ||
              (seen.find("\"" + n + "\"") != std::string::npos && seen.find("\"name\"") != std::string::npos))
            limit = write_limit;
        }
      }
      tail += piece;
      if (tail.size() > 64) tail.erase(0, tail.size() - 64);
      emit(LlmEvent::Piece, piece);
      size_t to = tail.rfind("<think>"), tc = tail.rfind("</think>");
      if (to != std::string::npos || tc != std::string::npos)
        thinking = tc == std::string::npos || (to != std::string::npos && to > tc);
      if (tools && !thinking && (tail.find("</tool_call>") != std::string::npos ||
                    tail.find("<|tool_call_end|>") != std::string::npos)) {
        finished = true;
        break;
      }
      if (tools && tail.find("tool_call") != std::string::npos) calling = true;
      // Over the limit: wrap up at the end of this sentence or line.
      if (overrun && i >= limit && !thinking && !calling) {
        size_t last = piece.find_last_not_of(" \"')*_");
        if (piece.find('\n') != std::string::npos ||
            (last != std::string::npos && std::string(".!?").find(piece[last]) != std::string::npos))
          break;
      }
    }
    if (stop.stopped()) {
      finished = true;
      break;
    }
    if (!pass.empty()) continue;  // already decoded as a guess
    if (guess_max_ > 0 && single_ > 0 && i > 0) {
      guess.next(cached_, tok, std::min(limit + overrun - i - 1, n_ctx - 2 - (int)cached_.size()), pass);
      if (!pass.empty()) {
        pass.insert(pass.begin(), tok);
        double t0 = now_s();
        if (!decode_each(pass.data(), (int)pass.size(), (int)cached_.size())) return fail();
        took = now_s() - t0;
        cached_.insert(cached_.end(), pass.begin(), pass.end());
        at = 1;
        continue;
      }
    }
    if (!decode(&tok, 1, (int)cached_.size())) return fail();
  }
  if (!pass.empty()) {
    at--;  // the token the reply ended on is not kept, as in a single pass
    if (!settle(false)) return fail();
  }
  std::string rest = stop.rest();
  if (!rest.empty()) emit(LlmEvent::Piece, rest);
  truncated_ = !cancel_ && !finished && (i >= limit || (int)cached_.size() >= n_ctx - 1);
  if (i > 0 && !cancel_) typical_ = typical_ > 0 ? typical_ * 0.6 + i * 0.4 : i;
  roll_ = Snap();
  state_ = LlmState::Ready;
  emit(LlmEvent::Done);
}
