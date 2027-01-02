#include "vision_engine.h"

#include "gpu.h"
#include "llm.h"
#include "specs.h"
#include "voice.h"

#include "chat.h"
#include "chat-tts-norm.h"
#include "jinja/lexer.h"
#include "jinja/parser.h"
#include "jinja/runtime.h"
#include "json.h"
#include "llama.h"
#include "mtmd-helper.h"
#include "mtmd.h"

#include <algorithm>
#include <chrono>
#include <mutex>
#include <sys/stat.h>
#ifdef __GLIBC__
#include <malloc.h>
#endif
#include <ctime>
#include <fstream>
#include <functional>
#include <iterator>
#include <thread>

struct VisionEngine::Impl {
  std::string model_path, proj_path;
  llama_model *model = nullptr;
  llama_context *ctx = nullptr;
  mtmd_context *mctx = nullptr;
  llama_sampler *smpl = nullptr;
  llama_batch_ext *batch = nullptr;
  std::unique_ptr<ChatTemplate> chat;
  std::string tmpl, bos, eos;
  std::shared_ptr<common_tts_dicts> dicts;
  std::string tts_source;
  std::unique_ptr<jinja::program> tts_program;
  double used = 0;
  int64_t bytes = 0;
  int gpu = 0;
  int cores = 0;  // threads on the CPU, or 0 on the GPU
  // The model's state right after reading the last image, so another question about it starts from there.
  struct Seen {
    std::string key;  // image size, pixels and the prompt up to the end of the image
    std::vector<uint8_t> state;
    llama_pos pos = 0;
  } seen;
  ~Impl() {
    if (batch) llama_batch_ext_free(batch);
    if (smpl) llama_sampler_free(smpl);
    if (mctx) mtmd_free(mctx);
    if (ctx) llama_free(ctx);
    if (model) llama_model_free(model);
  }
};

using Addon = std::unique_ptr<VisionEngine::Impl>;

static double secs() { return std::chrono::duration<double>(std::chrono::steady_clock::now().time_since_epoch()).count(); }

static int64_t bytes_of(const std::string &p) {
  struct stat st {};
  return stat(p.c_str(), &st) == 0 ? (int64_t)st.st_size : 0;
}

static void give_back() {
#ifdef __GLIBC__
  malloc_trim(0);
#endif
}

namespace {
struct Pool {
  std::mutex mu;
  std::vector<Addon> idle;  // least recently used first
  std::mutex loading;       // one add-on loads at a time
};
Pool &pool() {
  static Pool p;
  return p;
}
}  // namespace

static const int64_t kGB = 1ll << 30;

#ifdef MATRIXCHAT_MTMD_THREADS
extern "C" void matrixchat_mtmd_set_threads(mtmd_context *ctx, int n);
#endif

#ifdef MATRIXCHAT_MTMD_ABORT
extern "C" void matrixchat_mtmd_set_abort(mtmd_context *ctx, bool (*cb)(void *), void *data);
#endif

// Lets `stop` interrupt image encoding while this is alive.
struct EncodeStop {
  mtmd_context *m = nullptr;
  EncodeStop(mtmd_context *ctx, const mtmd_input_chunk *c, std::atomic<bool> &stop) {
#ifdef MATRIXCHAT_MTMD_ABORT
    if (mtmd_input_chunk_get_type(c) != MTMD_INPUT_CHUNK_TYPE_IMAGE) return;
    m = ctx;
    matrixchat_mtmd_set_abort(m, [](void *d) { return static_cast<std::atomic<bool> *>(d)->load(); }, &stop);
#else
    (void)ctx, (void)c, (void)stop;
#endif
  }
  ~EncodeStop() {
#ifdef MATRIXCHAT_MTMD_ABORT
    if (m) matrixchat_mtmd_set_abort(m, nullptr, nullptr);
#endif
  }
};

// Cores kept busy by other programs, measured over the last second or so.
namespace {
struct Load {
  std::mutex mu;
  CpuUse from, prev;
  double others = 0, at = 0;
};
Load &cpu_load() {
  static Load l;
  return l;
}
}  // namespace

void watch_cpu() {
  Load &l = cpu_load();
  CpuUse now = cpu_use();
  std::lock_guard<std::mutex> g(l.mu);
  l.prev = l.from;
  l.from = now;
}

static double others_now(bool may_wait) {
  Load &l = cpu_load();
  CpuUse now = cpu_use();
  std::unique_lock<std::mutex> g(l.mu);
  CpuUse from = now.at - l.from.at >= 0.5 ? l.from : l.prev;
  if (from.at > 0 && now.at - from.at <= 5 && now.others_since(from) >= 0) {
    l.others = now.others_since(from), l.at = now.at;
  } else if (may_wait && now.at > 0 && (l.at == 0 || now.at - l.at > 5)) {
    g.unlock();
    std::this_thread::sleep_for(std::chrono::milliseconds(210));
    CpuUse later = cpu_use();
    g.lock();
    l.others = std::max(0.0, later.others_since(now)), l.at = later.at;
  }
  return l.others;
}

int media_threads(int wanted, bool gpu) {
  if (wanted > 0) return wanted;
  int logical = std::max(1, (int)std::thread::hardware_concurrency()), th = std::min(8, logical);
  return gpu ? th : prompt_threads(th, logical, others_now(true));
}

// Picks the threads for one add-on call and follows changes in other programs' load while it runs.
class Pacer {
 public:
  explicit Pacer(VisionEngine::Impl &v) : v_(v) {
    if (v.cores < 2) return;
    set(others_now(true));
    mark_ = cpu_use();
  }
  void tick() {
    if (v_.cores < 2 || secs() - mark_.at < 1) return;
    CpuUse now = cpu_use();
    double o = now.others_since(mark_);
    if (o < 0) return;
    mark_ = now;
    Load &l = cpu_load();
    {
      std::lock_guard<std::mutex> g(l.mu);
      l.others = o, l.at = now.at;
    }
    set(o);
  }

 private:
  void set(double others) {
    int th = prompt_threads(v_.cores, (int)std::thread::hardware_concurrency(), others);
    if (th == now_) return;
    now_ = th;
    llama_set_n_threads(v_.ctx, th, th);
#ifdef MATRIXCHAT_MTMD_THREADS
    matrixchat_mtmd_set_threads(v_.mctx, th);
#endif
  }
  VisionEngine::Impl &v_;
  CpuUse mark_;
  int now_ = 0;
};

// How long an idle add-on stays loaded, given the free memory.
static double keep_for(const Specs &s) {
  if (s.ram_total <= 0) return 120;
  if (s.ram_free < kGB) return 0;
  if (s.ram_free < 3 * kGB || s.ram_free < s.ram_total / 5) return 30;
  return 180;
}

void trim_addons(bool all) {
  Pool &p = pool();
  std::vector<Addon> gone;
  {
    std::lock_guard<std::mutex> l(p.mu);
    if (p.idle.empty()) return;
    Specs s = all ? Specs() : read_specs("/");
    double keep = all ? -1 : keep_for(s), now = secs();
    for (auto it = p.idle.begin(); it != p.idle.end();) {
      if (all || now - (*it)->used >= keep) gone.push_back(std::move(*it)), it = p.idle.erase(it);
      else ++it;
    }
  }
  if (!gone.empty()) gone.clear(), give_back();
}

void clear_addons() { trim_addons(true); }

void room_for_media() {
  {
    std::lock_guard<std::mutex> l(pool().mu);
    if (pool().idle.empty()) return;
  }
  Specs s = read_specs("/");
  if (s.ram_total <= 0 || s.ram_free < 8 * kGB || s.ram_free < s.ram_total / 2) clear_addons();
}

// Makes room for a model of `need` bytes by freeing idle add-ons.
static void make_room(int64_t need) {
  Pool &p = pool();
  std::vector<Addon> gone;
  {
    std::lock_guard<std::mutex> l(p.mu);
    if (p.idle.empty()) return;
    Specs s = read_specs("/");
    int64_t free = s.ram_free, reserve = std::max(2 * kGB, s.ram_total / 4);
    while (!p.idle.empty() && (s.ram_total <= 0 || free < need + reserve || p.idle.size() >= 2)) {
      free += p.idle.front()->bytes;
      gone.push_back(std::move(p.idle.front()));
      p.idle.erase(p.idle.begin());
    }
  }
  if (!gone.empty()) gone.clear(), give_back();
}

VisionEngine::VisionEngine() : impl_(new Impl) {}
VisionEngine::~VisionEngine() { unload(); }

void VisionEngine::preload(const std::string &model, const std::string &mmproj, int threads, const std::string &file,
                           const std::string &prompt, bool think) {
  if (model.empty() || mmproj.empty()) return;
  if (pre_busy_) {
    if (ahead_ != file) drop_ = true;  // the image being read is no longer the one attached
    return;
  }
  settle();
  last_model_ = model, last_proj_ = mmproj;
  ahead_ = file;
  drop_ = false;
  if (!file.empty()) {
    pre_busy_ = true;
    pre_ = std::thread([this, model, mmproj, threads, file, prompt, think] {
      std::string e, answer;
      if (load_now(model, mmproj, threads, e)) {
        llama_set_abort_callback(impl_->ctx, [](void *d) { return static_cast<std::atomic<bool> *>(d)->load(); }, &drop_);
        Image img;
        struct stat st {};
        if (!drop_ && mtmd_support_vision(impl_->mctx) && stat(file.c_str(), &st) == 0 && st.st_size <= (50ll << 20) &&
            load_image(file, img)) {
          img = shrink(img, 1024);
          try {
            run(mtmd_bitmap_init((uint32_t)img.w, (uint32_t)img.h, img.rgb.data()), prompt, think, 0, answer, e,
                "You are a helpful assistant.", true);
          } catch (...) {
          }
          release_mapped_pages(impl_->model_path);
          release_mapped_pages(impl_->proj_path);
        }
        park();
      }
      pre_busy_ = false;
    });
    return;
  }
  {
    Pool &p = pool();
    std::lock_guard<std::mutex> l(p.mu);
    for (auto &a : p.idle)
      if (a->model_path == model && a->proj_path == mmproj) {
        a->used = secs();
        return;
      }
  }
  pre_busy_ = true;
  pre_ = std::thread([this, model, mmproj, threads] {
    std::string e;
    if (load_now(model, mmproj, threads, e)) park();
    pre_busy_ = false;
  });
}

void VisionEngine::settle() {
  if (pre_.joinable()) drop_ = true, pre_.join();
  ahead_.clear();
}

void VisionEngine::unload() {
  settle();
  free_now();
  if (last_model_.empty()) return;
  Addon gone;
  {
    Pool &p = pool();
    std::lock_guard<std::mutex> l(p.mu);
    for (auto it = p.idle.begin(); it != p.idle.end(); ++it)
      if ((*it)->model_path == last_model_ && (*it)->proj_path == last_proj_) {
        gone = std::move(*it);
        p.idle.erase(it);
        break;
      }
  }
  last_model_.clear(), last_proj_.clear();
  if (gone) gone.reset(), give_back();
}

void VisionEngine::free_now() {
  if (impl_->model) impl_.reset(new Impl), give_back();
  else impl_.reset(new Impl);
}

void VisionEngine::park() {
  if (!impl_->model || impl_->model_path.empty()) return;
  impl_->used = secs();
  llama_set_abort_callback(impl_->ctx, nullptr, nullptr);
  Pool &p = pool();
  std::lock_guard<std::mutex> l(p.mu);
  p.idle.push_back(std::move(impl_));
  impl_.reset(new Impl);
}

static std::string piece(const llama_vocab *v, llama_token t, bool special) {
  char buf[256];
  int n = llama_token_to_piece(v, t, buf, sizeof buf, 0, special);
  if (n >= 0) return std::string(buf, n);
  std::string s(-n, '\0');
  llama_token_to_piece(v, t, &s[0], (int)s.size(), 0, special);
  return s;
}

// Returns the model to the shared pool when a call ends.
struct Parker {
  std::function<void()> f;
  ~Parker() { f(); }
};

// Drops model-file pages the loaded weights no longer need. Runs before Parker.
static void drop_file_pages(VisionEngine::Impl *impl) {
  if (!impl || !impl->model) return;
  release_mapped_pages(impl->model_path);
  release_mapped_pages(impl->proj_path);
}

static bool stop_now(void *d) { return static_cast<VisionEngine *>(d)->cancel.load(); }

bool VisionEngine::load(const std::string &model, const std::string &mmproj, int threads, std::string &error) {
  settle();
  last_model_ = model, last_proj_ = mmproj;
  return load_now(model, mmproj, threads, error);
}

bool VisionEngine::load_now(const std::string &model, const std::string &mmproj, int threads, std::string &error) {
  if (impl_->model_path != model || impl_->proj_path != mmproj || !impl_->model) {
    park();
    Pool &p = pool();
    std::lock_guard<std::mutex> one(p.loading);
    int gpu = gpu_layers();
    {
      std::lock_guard<std::mutex> l(p.mu);
      for (auto it = p.idle.begin(); it != p.idle.end(); ++it)
        if ((*it)->model_path == model && (*it)->proj_path == mmproj && (*it)->gpu == gpu) {
          impl_ = std::move(*it);
          p.idle.erase(it);
          llama_set_abort_callback(impl_->ctx, stop_now, this);
          return true;
        }
    }
    int64_t bytes = bytes_of(model) + bytes_of(mmproj);
    make_room(bytes + bytes / 4);
    Impl &v = *impl_;
    v.bytes = bytes, v.gpu = gpu;
    auto fail = [&](const std::string &e) {
      error = e;
      free_now();
      return false;
    };
    mtmd_helper_log_set([](ggml_log_level, const char *, void *) {}, nullptr);
    llama_model_params mp = llama_model_default_params();
    mp.n_gpu_layers = gpu_layers_for(model);
    mp.devices = gpu_devices(mp.n_gpu_layers);
    v.model = llama_model_load_from_file(model.c_str(), mp);
    if (!v.model && mp.n_gpu_layers) {
      mp.n_gpu_layers = 0;
      mp.devices = gpu_devices(0);
      v.model = llama_model_load_from_file(model.c_str(), mp);
    }
    if (!v.model) return fail("Could not load the model " + model);
    int th = model_threads(threads);
    llama_context_params cp = llama_context_default_params();
    cp.n_ctx = std::min(4096, std::max(1024, llama_model_n_ctx_train(v.model)));
    cp.n_batch = 1024;
    cp.n_ubatch = 1024;
    cp.n_threads = cp.n_threads_batch = th;
    cp.abort_callback = stop_now;
    cp.abort_callback_data = this;
    cp.offload_kqv = cp.op_offload = mp.n_gpu_layers > 0;
    v.ctx = llama_init_from_model(v.model, cp);
    if (!v.ctx && mp.n_gpu_layers) {
      llama_model_free(v.model);
      mp.n_gpu_layers = 0;
      mp.devices = gpu_devices(0);
      cp.offload_kqv = cp.op_offload = false;
      v.model = llama_model_load_from_file(model.c_str(), mp);
      if (!v.model) return fail("Could not load the model " + model);
      v.ctx = llama_init_from_model(v.model, cp);
    }
    if (!v.ctx) return fail("Could not create a context for the model.");
    mtmd_context_params vp = mtmd_context_params_default();
    vp.use_gpu = mp.n_gpu_layers > 0;
    vp.n_threads = th;
    vp.print_timings = false;
    vp.warmup = false;
    vp.image_max_tokens = 1280;
    v.mctx = mtmd_init_from_file(mmproj.c_str(), v.model, vp);
    if (!v.mctx && vp.use_gpu) {
      vp.use_gpu = false;
      v.mctx = mtmd_init_from_file(mmproj.c_str(), v.model, vp);
    }
    if (!v.mctx) return fail("Could not load the projector " + mmproj);
    const llama_vocab *vocab = llama_model_get_vocab(v.model);
    v.smpl = llama_sampler_chain_init(llama_sampler_chain_default_params());
    llama_sampler_chain_add(v.smpl, llama_sampler_init_top_k(50));
    llama_sampler_chain_add(v.smpl, llama_sampler_init_penalties(llama_vocab_n_tokens(vocab), 64, 1.1f, 0.0f, 0.0f));
    llama_sampler_chain_add(v.smpl, llama_sampler_init_temp(0.1f));
    llama_sampler_chain_add(v.smpl, llama_sampler_init_dist((uint32_t)std::time(nullptr)));
    v.batch = llama_batch_ext_init(v.ctx);
    const char *src = llama_model_chat_template(v.model, nullptr);
    auto tok = [&](llama_token t) { return t == LLAMA_TOKEN_NULL ? std::string() : piece(vocab, t, true); };
    std::string fmt = src ? "" : guess_format(model.substr(model.find_last_of('/') + 1));
    v.chat.reset(new ChatTemplate(src ? src : "", "", tok(llama_vocab_bos(vocab)), tok(llama_vocab_eos(vocab)), fmt));
    v.tmpl = src ? src : "";
    v.bos = tok(llama_vocab_bos(vocab));
    v.eos = tok(llama_vocab_eos(vocab));
    v.cores = mp.n_gpu_layers > 0 ? 0 : th;
    v.model_path = model;
    v.proj_path = mmproj;
  }
  return true;
}

bool load_image(const std::string &path, Image &img) {
  mtmd_helper_log_set([](ggml_log_level, const char *, void *) {}, nullptr);
  std::ifstream f(path, std::ios::binary);
  std::string data((std::istreambuf_iterator<char>(f)), std::istreambuf_iterator<char>());
  auto opt = mtmd_helper_init_opt_default();
  mtmd_helper_media_meta meta{};
  if (data.empty() || mtmd_helper_get_media_meta((const unsigned char *)data.data(), data.size(), opt, &meta) != 0 ||
      meta.type != MTMD_HELPER_MEDIA_TYPE_IMAGE || (uint64_t)meta.width * meta.height > 60000000)
    return false;
  auto w = mtmd_helper_bitmap_init_from_buf(nullptr, (const unsigned char *)data.data(), data.size(), false, opt);
  if (!w.bitmap) return false;
  img.w = (int)mtmd_bitmap_get_nx(w.bitmap);
  img.h = (int)mtmd_bitmap_get_ny(w.bitmap);
  const unsigned char *d = mtmd_bitmap_get_data(w.bitmap);
  img.rgb.assign(d, d + mtmd_bitmap_get_n_bytes(w.bitmap));
  mtmd_bitmap_free(w.bitmap);
  return img.w > 0 && img.h > 0 && img.rgb.size() == (size_t)img.w * img.h * 3;
}

bool VisionEngine::ask(const std::string &model, const std::string &mmproj, const Image &img,
                       const std::string &prompt, bool think, int threads, std::string &answer, std::string &error, int limit) {
  Parker done_with{[this] { park(); }};
  answer.clear();
  if (!load(model, mmproj, threads, error)) return false;
  if (!mtmd_support_vision(impl_->mctx)) {
    error = mmproj + " is not an image projector.";
    unload();
    return false;
  }
  bool ok = run(mtmd_bitmap_init((uint32_t)img.w, (uint32_t)img.h, img.rgb.data()), prompt, think,
                limit > 0 ? limit : think ? 768 : 160, answer, error);
  if (impl_->model) {
    release_mapped_pages(impl_->model_path);
    release_mapped_pages(impl_->proj_path);
  }
  return ok;
}

bool VisionEngine::ask_file(const std::string &model, const std::string &mmproj, const std::string &file, const std::string &prompt,
                            bool think, int threads, int limit, std::string &answer, std::string &error) {
  Parker done_with{[this] { park(); }};
  answer.clear();
  if (!ahead_.empty() && ahead_ == file && last_model_ == model && last_proj_ == mmproj) {
    while (pre_busy_ && !cancel) std::this_thread::sleep_for(std::chrono::milliseconds(10));
    if (cancel) {
      settle();
      error = "Stopped.";
      return false;
    }
  }
  Image img;
  if (load_image(file, img)) {
    if (!load(model, mmproj, threads, error)) return false;
    if (!mtmd_support_vision(impl_->mctx)) {
      error = "That model cannot read images.";
      return false;
    }
    img = shrink(img, 1024);
    bool ok = run(mtmd_bitmap_init((uint32_t)img.w, (uint32_t)img.h, img.rgb.data()), prompt, think, limit, answer, error);
    if (impl_->model) {
      release_mapped_pages(impl_->model_path);
      release_mapped_pages(impl_->proj_path);
    }
    return ok;
  }
  if (!load(model, mmproj, threads, error)) return false;
  if (!mtmd_support_audio(impl_->mctx)) {
    error = "Could not read that file.";
    return false;
  }
  auto w = mtmd_helper_bitmap_init_from_file(impl_->mctx, file.c_str(), false, mtmd_helper_init_opt_default());
  if (!w.bitmap) {
    error = "Could not read that audio file.";
    return false;
  }
  bool ok = run(w.bitmap, prompt, think, limit, answer, error);
  drop_file_pages(impl_.get());
  return ok;
}

bool VisionEngine::run(void *bitmap, const std::string &prompt, bool think, int max_out, std::string &answer, std::string &error,
                       const std::string &system, bool ahead) {
  std::atomic<bool> &stop = ahead ? drop_ : cancel;
  mtmd_bitmap *bmp = (mtmd_bitmap *)bitmap;
  Impl &v = *impl_;
  const llama_vocab *vocab = llama_model_get_vocab(v.model);
  const std::string marker = "@@DAN_IMAGE@@";
  Message m{Role::User, marker + prompt, 0, ""};
  auto parts = v.chat->render(system, {&m}, false, think);

  std::vector<std::string> texts;
  std::vector<int> kinds;  // 0 template, 1 input, 2 image
  std::string tail;
  bool placed = false;
  for (auto &p : parts) {
    tail += p.text;
    size_t at = placed ? std::string::npos : p.text.find(marker);
    if (at == std::string::npos) {
      texts.push_back(p.text), kinds.push_back(p.input ? 1 : 0);
      continue;
    }
    placed = true;
    texts.push_back(p.text.substr(0, at)), kinds.push_back(p.input ? 1 : 0);
    texts.push_back(""), kinds.push_back(2);
    texts.push_back(p.text.substr(at + marker.size())), kinds.push_back(p.input ? 1 : 0);
  }
  if (!placed) {
    mtmd_bitmap_free(bmp);
    error = "Could not place the image in the vision model's prompt.";
    return false;
  }
  std::vector<mtmd_input_text> in(texts.size());
  std::vector<mtmd_input_part> ps;
  for (size_t i = 0; i < texts.size(); i++) {
    if (kinds[i] == 2) {
      ps.push_back({nullptr, bmp});
      continue;
    }
    if (texts[i].empty()) continue;
    in[i] = {texts[i].c_str(), texts[i].size(), false, kinds[i] == 0};
    ps.push_back({&in[i], nullptr});
  }
  std::vector<const mtmd_input_part *> ptrs;
  for (auto &p : ps) ptrs.push_back(&p);
  llama_token bos = llama_vocab_bos(vocab);
  bool add_bos = llama_vocab_get_add_bos(vocab) && bos != LLAMA_TOKEN_NULL && tail.rfind(piece(vocab, bos, true), 0) != 0;
  mtmd_input_chunks *chunks = mtmd_input_chunks_init();
  int rc = mtmd_tokenize_from_parts(v.mctx, chunks, ptrs.data(), ptrs.size(), add_bos);
  std::string key;
  if (rc == 0 && !mtmd_bitmap_is_audio(bmp) && !llama_model_has_encoder(v.model)) {
    key = std::to_string(mtmd_bitmap_get_nx(bmp)) + "x" + std::to_string(mtmd_bitmap_get_ny(bmp)) + ":";
    key.append((const char *)mtmd_bitmap_get_data(bmp), mtmd_bitmap_get_n_bytes(bmp));
  }
  mtmd_bitmap_free(bmp);
  if (rc != 0) {
    mtmd_input_chunks_free(chunks);
    error = "Could not prepare the input for the model.";
    return false;
  }
  int n_ctx = (int)llama_n_ctx(v.ctx);
  if ((int)mtmd_helper_get_n_tokens(chunks) > n_ctx - 256) {
    mtmd_input_chunks_free(chunks);
    error = "The input is too large for the model.";
    return false;
  }
  llama_set_embeddings(v.ctx, false);
  llama_memory_clear(llama_get_memory(v.ctx), true);
  llama_sampler_reset(v.smpl);
  llama_pos pos = 0;
  size_t n = mtmd_input_chunks_size(chunks);
  size_t upto = 0, from = 0;  // chunks up to and including the last piece of the image
  if (!key.empty()) {
    for (size_t i = 0; i < n; i++)
      if (mtmd_input_chunk_get_type(mtmd_input_chunks_get(chunks, i)) == MTMD_INPUT_CHUNK_TYPE_IMAGE) upto = i + 1;
    if (upto == n) upto = 0;  // the last chunk has to be read for its logits
    for (size_t i = 0; i < upto; i++) {
      const mtmd_input_chunk *c = mtmd_input_chunks_get(chunks, i);
      size_t len = 0;
      if (mtmd_input_chunk_save(c, nullptr, 0, &len) != 0) { upto = 0; break; }
      std::string meta(len, '\0');
      if (mtmd_input_chunk_save(c, &meta[0], len, &len) != 0) { upto = 0; break; }
      key += std::to_string(len) + ":" + meta;
    }
  }
  if (upto && !v.seen.state.empty() && v.seen.key == key) {
    if (llama_state_seq_set_data(v.ctx, v.seen.state.data(), v.seen.state.size(), 0) > 0) {
      from = upto, pos = v.seen.pos;
    } else {
      llama_memory_clear(llama_get_memory(v.ctx), true);
      v.seen = Impl::Seen();
    }
  }
  Pacer pace(v);
  if (ahead) n = upto;
  for (size_t i = from; i < n && rc == 0; i++) {
    if (stop) break;
    pace.tick();
    {
      EncodeStop guard(v.mctx, mtmd_input_chunks_get(chunks, i), stop);
      rc = mtmd_helper_eval_chunk_single(v.mctx, v.ctx, mtmd_input_chunks_get(chunks, i), pos, 0, 1024, i + 1 == n, &pos);
    }
    if (rc == 0 && upto && i + 1 == upto && !stop) {
      v.seen = Impl::Seen();
      size_t size = llama_state_seq_get_size(v.ctx, 0);
      if (size > 0 && size <= (128u << 20)) {
        v.seen.state.resize(size);
        v.seen.state.resize(llama_state_seq_get_data(v.ctx, v.seen.state.data(), size, 0));
        v.seen.key = std::move(key);
        v.seen.pos = pos;
      }
    }
  }
  mtmd_input_chunks_free(chunks);
  if (ahead) return rc == 0;
  if (cancel) {
    error = "Stopped.";
    return false;
  }
  if (rc != 0) {
    error = "The model failed to read the input.";
    return false;
  }
  if (tail.size() > 64) tail.erase(0, tail.size() - 64);
  size_t open = tail.rfind("<think>");
  if (open != std::string::npos && tail.find("</think>", open) == std::string::npos) answer = "<think>";
  int limit = std::min(max_out, n_ctx - (int)pos - 1);
  for (int i = 0; i < limit && !cancel; i++) {
    pace.tick();
    llama_token t = llama_sampler_sample(v.smpl, v.ctx, -1);
    if (llama_vocab_is_eog(vocab, t)) break;
    std::string s = piece(vocab, t, false);
    if (s.empty()) {
      std::string sp = piece(vocab, t, true);
      if (sp.find("think") != std::string::npos || sp.find("box") != std::string::npos) s = sp;
    }
    answer += s;
    llama_batch_ext_clear(v.batch);
    int idx = llama_batch_ext_add_token(v.batch, 0, t);
    llama_batch_ext_set_pos(v.batch, idx, &pos);
    llama_batch_ext_set_output_logits(v.batch, idx, true);
    if (llama_process(v.ctx, LLAMA_PROCESS_TYPE_DECODE, v.batch) != 0) break;
    pos++;
  }
  if (cancel) {
    error = "Stopped.";
    return false;
  }
  return true;
}

bool VisionEngine::listen(const std::string &model, const std::string &mmproj, const std::string &file, int threads,
                          std::string &text, std::string &error, bool keep_loaded) {
  Parker done_with{[this, keep_loaded] { if (!keep_loaded) park(); }};
  Parker drop{[this, keep_loaded] { if (!keep_loaded) drop_file_pages(impl_.get()); }};
  text.clear();
  if (!load(model, mmproj, threads, error)) return false;
  Impl &v = *impl_;
  if (!mtmd_support_audio(v.mctx)) {
    error = "That voice model cannot listen to speech.";
    return false;
  }
  auto w = mtmd_helper_bitmap_init_from_file(v.mctx, file.c_str(), false, mtmd_helper_init_opt_default());
  if (!w.bitmap || !mtmd_bitmap_is_audio(w.bitmap)) {
    if (w.bitmap) mtmd_bitmap_free(w.bitmap);
    error = "Could not read that audio. Use a WAV, MP3 or FLAC file.";
    return false;
  }
  std::string system, prompt = "Transcribe audio to text";
  if (v.tmpl.find("<additional_tools>") != std::string::npos || v.tmpl.find("List of tools: [") != std::string::npos)
    system = "Perform ASR.", prompt.clear();
  else if (v.tmpl.find("<asr_text>") != std::string::npos) prompt.clear();
  auto hear = [&](mtmd_bitmap *b, std::string &out) {
    std::string answer;
    if (!run(b, prompt, false, 400, answer, error, system)) return false;
    size_t a = answer.find("<asr_text>");
    if (a != std::string::npos) answer.erase(0, a + 10);
    out = trim(answer);
    return true;
  };
  const float *pcm = (const float *)mtmd_bitmap_get_data(w.bitmap);
  size_t n = mtmd_bitmap_get_n_bytes(w.bitmap) / sizeof(float);
  int rate = mtmd_get_audio_sample_rate(v.mctx);
  if (!pcm || rate <= 0 || audio_cut(pcm, n, 0, rate) == n) return hear(w.bitmap, text);
  // One pass holds only so much audio and text, so a long recording is transcribed piece by piece.
  std::string all;
  bool ok = true;
  for (size_t from = 0; from < n && ok;) {
    size_t to = audio_cut(pcm, n, from, rate);
    if (cancel) {
      error = "Stopped.", ok = false;
      break;
    }
    // Digital silence holds no speech, and models tend to invent some there.
    bool sound = false;
    for (size_t i = from; i < to && !sound; i++) sound = pcm[i] > 0.001f || pcm[i] < -0.001f;
    std::string part;
    if (sound) ok = hear(mtmd_bitmap_init_from_audio(to - from, pcm + from), part);
    join_transcript(all, part);
    from = to;
  }
  mtmd_bitmap_free(w.bitmap);
  if (ok) text = std::move(all);
  return ok;
}

bool VisionEngine::speak(const std::string &model, const std::string &mmproj, const std::string &text, const std::string &voice,
                         const std::string &out, int threads, std::string &error,
                         const std::function<void(const std::string &, int)> &live, bool keep_loaded) {
  Parker done_with{[this, keep_loaded] { if (!keep_loaded) park(); }};
  Parker drop{[this, keep_loaded] { if (!keep_loaded) drop_file_pages(impl_.get()); }};
  if (!load(model, mmproj, threads, error)) return false;
  Impl &v = *impl_;
  auto info = mtmd_gen_audio_get_info(v.mctx);
  if (info.type == MTMD_GEN_AUDIO_TYPE_NONE) {
    error = "That voice model cannot speak.";
    return false;
  }
  std::string who = voice;
  mtmd_bitmap *ref = nullptr;
  if (info.n_voices > 0) {
    if (!who.empty()) ref = mtmd_gen_audio_get_voice(v.mctx, who.c_str());
    if (!ref) {
      who = mtmd_gen_audio_voice_name(v.mctx, 0);
      ref = mtmd_gen_audio_get_voice(v.mctx, who.c_str());
    }
  }
  std::string prompt = text;
  if (const char *src = llama_model_chat_template(v.model, "tts")) {
    if (!v.dicts) {
      v.dicts = std::make_shared<common_tts_dicts>();
      for (int32_t i = 0; i < llama_model_meta_arr_n(v.model, "tokenizer.tts_dicts"); i++) {
        std::string name = llama_model_meta_arr_str(v.model, "tokenizer.tts_dicts", i);
        std::string k = "tokenizer.tts_dict." + name + ".keys", val = "tokenizer.tts_dict." + name + ".values";
        int32_t n = llama_model_meta_arr_n(v.model, k.c_str());
        if (n < 0 || llama_model_meta_arr_n(v.model, val.c_str()) != n) continue;
        auto &d = (*v.dicts)[name];
        d.keys.reserve(n), d.values.reserve(n);
        for (int32_t j = 0; j < n; j++) {
          d.keys.emplace_back(llama_model_meta_arr_str(v.model, k.c_str(), j));
          d.values.emplace_back(llama_model_meta_arr_str(v.model, val.c_str(), j));
        }
      }
    }
    try {
      if (!v.tts_program) {
        jinja::lexer lexer;
        auto res = lexer.tokenize(src);
        v.tts_program = std::make_unique<jinja::program>(jinja::parse_from_tokens(res));
        v.tts_source = res.source;
      }
      jinja::context ctx(v.tts_source);
      mtmd_context *mc = v.mctx;
      common_chat_tts_norm_add_builtins(ctx, v.dicts, [mc](const std::string &word) {
        char buf[512];
        return mtmd_gen_audio_g2p(mc, word.c_str(), buf, sizeof buf) > 0 ? std::string(buf) : std::string();
      });
      common_json vars = common_json::object();
      vars["messages"] = common_json::array({common_json::object({{"role", "user"}, {"content", text}})});
      vars["language"] = "";
      vars["voice"] = who;
      jinja::global_from_json(ctx, vars, false);
      ctx.set_val("bos_token", jinja::mk_val<jinja::value_string>(v.bos));
      ctx.set_val("eos_token", jinja::mk_val<jinja::value_string>(v.eos));
      jinja::runtime rt(ctx);
      prompt = jinja::runtime::gather_string_parts(rt.execute(*v.tts_program))->as_string().str();
    } catch (const std::exception &e) {
      if (ref) mtmd_bitmap_free(ref);
      error = std::string("Could not prepare the text to speak: ") + e.what();
      return false;
    }
  }
  llama_memory_clear(llama_get_memory(v.ctx), true);
  llama_set_embeddings(v.ctx, true);
  llama_sampler_reset(v.smpl);
  Pacer pace(v);
  mtmd_helper_gen_audio *g = mtmd_helper_gen_audio_init(v.ctx, v.mctx);
  auto done = [&](const std::string &e) {
    if (g) mtmd_helper_gen_audio_free(g);
    if (ref) mtmd_bitmap_free(ref);
    llama_set_embeddings(v.ctx, false);
    error = e;
    return e.empty();
  };
  if (!g) return done("The voice model could not start speaking.");
  mtmd_helper_gen_audio_inp inp = mtmd_helper_gen_audio_inp_default();
  inp.seq_id = 0;
  inp.prompt = prompt.c_str();
  inp.prompt_len = prompt.size();
  inp.speaker_ref = ref;
  inp.lang = "";
  inp.out_type = MTMD_HELPER_GEN_AUDIO_OUTTYPE_WAV;
  // LFM3-Audio decodes each frame as it goes either way, so streaming gives the same audio.
  inp.stream = live && info.type == MTMD_GEN_AUDIO_TYPE_LFM3A && info.n_channels == 1 && info.sample_rate > 0;
  if (mtmd_helper_gen_audio_set_input(g, &inp) != 0) return done("The voice model could not read that text.");
  for (;;) {
    if (cancel) return done("Stopped.");
    pace.tick();
    int rc = mtmd_helper_gen_audio_step_prompt(g, (int32_t)llama_n_batch(v.ctx));
    if (rc < 0) return done("The voice model failed while reading the text.");
    if (rc == 0) break;
  }
  int limit = mtmd_helper_gen_audio_max_frames(g);
  if (limit <= 0 || limit > 1500) limit = 1500;
  llama_token t = llama_sampler_sample(v.smpl, v.ctx, -1);
  const float *h = llama_get_embeddings_ith(v.ctx, -1);
  bool stop = false;
  std::string wav;  // everything streamed so far, header first
  size_t sent = 0;
  auto pull = [&] {
    int32_t r = 0;
    const char *d = nullptr;
    size_t n = 0;
    if (mtmd_helper_gen_audio_get_output(g, &r, &d, &n, nullptr) != 0) return false;
    if (n) wav.append(d, n);
    if (sent && wav.size() > sent) live(wav.substr(sent), r), sent = wav.size();
    return true;
  };
  const double began = secs(), expect = inp.stream ? speech_length(text) : 0;
  for (int i = 0; i < limit && !stop; i++) {
    if (cancel) return done("Stopped.");
    pace.tick();
    const float *next = nullptr;
    if (mtmd_helper_gen_audio_step_gen(g, t, h, &next, &stop) != 0) return done("The voice model failed while speaking.");
    if (inp.stream) {
      if (!pull()) return done("The voice model failed while speaking.");
      if (!sent && !stop && wav.size() > 44 &&
          speech_ready((double)(wav.size() - 44) / 2 / info.sample_rate, secs() - began, expect)) {
        live(wav.substr(44), info.sample_rate);
        sent = wav.size();
      }
    }
    if (!next) break;
    h = next;
    if (!stop) t = llama_sampler_sample(v.smpl, v.ctx, -1);
  }
  int32_t rate = 0;
  const char *data = nullptr;
  size_t len = 0;
  int64_t samples = 0;
  if (inp.stream) {
    if (mtmd_helper_gen_audio_flush(g) != 0 || !pull() || wav.size() <= 44) return done("The voice model produced no audio.");
    auto put = [&](size_t at, uint32_t n) {
      for (int k = 0; k < 4; k++) wav[at + k] = (char)(n >> (8 * k));
    };
    put(4, (uint32_t)wav.size() - 8), put(40, (uint32_t)wav.size() - 44);
    data = wav.data(), len = wav.size();
  } else if (mtmd_helper_gen_audio_get_output(g, &rate, &data, &len, &samples) != 0 || !data || samples <= 0)
    return done("The voice model produced no audio.");
  std::ofstream f(out, std::ios::binary);
  f.write(data, (std::streamsize)len);
  if (!f) return done("Could not save the speech.");
  return done("");
}
