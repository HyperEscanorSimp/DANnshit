#include "gpu.h"

#include "llm.h"
#include "models.h"
#include "store.h"

#include "ggml-backend.h"
#include "gguf.h"
#include "llama.h"

#include <algorithm>
#include <atomic>
#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <mutex>
#include <sstream>
#include <signal.h>
#include <sys/stat.h>
#include <unistd.h>
#include <vector>
#ifdef _WIN32
#include <thread>
#endif

static std::atomic<int> chosen{0};

std::string gpu_backend() {
#ifdef MATRIXCHAT_GPU
  return MATRIXCHAT_GPU;
#else
  return "";
#endif
}

static ggml_backend_dev_t find_gpu() {
  if (gpu_backend().empty()) return nullptr;
  ggml_backend_dev_t igpu = nullptr;
  for (size_t i = 0; i < ggml_backend_dev_count(); i++) {
    ggml_backend_dev_t d = ggml_backend_dev_get(i);
    auto t = ggml_backend_dev_type(d);
    if (t == GGML_BACKEND_DEVICE_TYPE_GPU) return d;
    if (t == GGML_BACKEND_DEVICE_TYPE_IGPU && !igpu) igpu = d;
  }
  return igpu;
}

std::string gpu_device() {
  ggml_backend_dev_t d = find_gpu();
  if (!d) return "";
  size_t free = 0, total = 0;
  ggml_backend_dev_memory(d, &free, &total);
  return std::string(ggml_backend_dev_description(d)) + " (" + human_size((double)free) + " of " + human_size((double)total) + " free)";
}

void set_gpu_layers(int layers) { chosen = layers; }
int gpu_layers() { return chosen; }

int gpu_layers_for(const std::string &model) {
  int want = chosen;
  ggml_backend_dev_t d = want ? find_gpu() : nullptr;
  if (!d) return 0;
  if (want > 0) return want;
  size_t free = 0, total = 0;
  ggml_backend_dev_memory(d, &free, &total);
  struct stat st;
  if (stat(model.c_str(), &st) != 0) return 0;
  double room = (double)free * 0.85 - 400e6, size = (double)st.st_size;
  if (room <= 0) return 0;
  if (size <= room) return 999;
  gguf_init_params p{true, nullptr};
  gguf_context *g = gguf_init_from_file(model.c_str(), p);
  if (!g) return 0;
  int layers = 0;
  for (int64_t i = 0; i < gguf_get_n_kv(g); i++) {
    const char *k = gguf_get_key(g, i);
    size_t n = std::strlen(k);
    if (n > 12 && !std::strcmp(k + n - 12, ".block_count") && gguf_get_kv_type(g, i) == GGUF_TYPE_UINT32) {
      layers = (int)gguf_get_val_u32(g, i);
      break;
    }
  }
  gguf_free(g);
  return std::max(0, (int)(layers * room / size));
}

std::string gpu_name() {
  ggml_backend_dev_t d = find_gpu();
  return d ? ggml_backend_dev_description(d) : "";
}

ggml_backend_device **gpu_devices(int layers) {
  static ggml_backend_dev_t none[1] = {nullptr};
  static ggml_backend_dev_t one[2] = {nullptr, nullptr};
  if (gpu_backend().empty()) return nullptr;
  if (layers <= 0) return none;
  one[0] = find_gpu();
  return one[0] ? one : none;
}

#ifdef _WIN32
bool gpu_present() { return dan_gpu_present(); }
#else
static std::string read1(const std::string &p) {
  std::ifstream f(p);
  std::string s;
  std::getline(f, s);
  return s;
}

bool gpu_present() {
  namespace fs = std::filesystem;
  std::error_code ec;
  bool card = false;
  for (auto &d : fs::directory_iterator("/sys/class/drm", ec)) {
    std::string n = d.path().filename().string();
    if (n.rfind("renderD", 0) != 0) continue;
    std::string v = read1(d.path().string() + "/device/vendor");
    // NVIDIA, AMD and Intel GPUs.
    if (v == "0x10de" || v == "0x1002" || v == "0x8086") card = true;
  }
  if (!card && fs::exists("/dev/nvidia0", ec)) card = true;
  if (!card) return false;
  bool icd = false;
  for (const char *dir : {"/usr/share/vulkan/icd.d", "/etc/vulkan/icd.d", "/usr/local/share/vulkan/icd.d"})
    for (auto &f : fs::directory_iterator(dir, ec)) {
      std::string n = f.path().filename().string();
      if (n.find(".json") != std::string::npos && n.rfind("lvp", 0) != 0) icd = true;
    }
  if (!icd || find_program("python3").empty()) return false;
  for (const char *lib : {"/usr/lib/x86_64-linux-gnu/libvulkan.so.1", "/usr/lib/aarch64-linux-gnu/libvulkan.so.1", "/usr/lib64/libvulkan.so.1",
                          "/usr/lib/libvulkan.so.1", "/lib/x86_64-linux-gnu/libvulkan.so.1"})
    if (fs::exists(lib, ec)) return true;
  return false;
}
#endif

static double ms_now() {
  return std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now().time_since_epoch()).count();
}

// Milliseconds for a short prompt and a few generated tokens, or -1 on failure.
static double time_model(const std::string &path, int layers, int threads) {
  llama_model_params mp = llama_model_default_params();
  mp.n_gpu_layers = layers;
  mp.use_extra_bufts = repack_weights(path);
  mp.devices = gpu_devices(layers);
  llama_model *m = llama_model_load_from_file(path.c_str(), mp);
  if (!m) return -1;
  llama_context_params cp = llama_context_default_params();
  cp.n_ctx = 512, cp.n_batch = cp.n_ubatch = 256;
  cp.n_threads = cp.n_threads_batch = threads;
  cp.offload_kqv = cp.op_offload = layers > 0;
  llama_context *c = llama_init_from_model(m, cp);
  if (!c) return llama_model_free(m), -1;
  llama_batch_ext *b = llama_batch_ext_init(c);
  int vocab = llama_vocab_n_tokens(llama_model_get_vocab(m));
  auto step = [&](int n, int pos) {
    llama_batch_ext_clear(b);
    for (int i = 0; i < n; i++) {
      int idx = llama_batch_ext_add_token(b, 0, (llama_token)((100 + (pos + i) * 37) % std::max(1, vocab)));
      llama_pos p = pos + i;
      llama_batch_ext_set_pos(b, idx, &p);
    }
    llama_batch_ext_set_output_logits(b, n - 1, true);
    if (llama_process(c, LLAMA_PROCESS_TYPE_DECODE, b) != 0) return false;
    llama_synchronize(c);
    return llama_get_logits_ith(c, -1) != nullptr;
  };
  auto round = [&](int prompt, int tokens) -> double {
    llama_memory_clear(llama_get_memory(c), true);
    double t0 = ms_now();
    if (!step(prompt, 0)) return -1;
    for (int i = 0; i < tokens; i++)
      if (!step(1, prompt + i)) return -1;
    return ms_now() - t0;
  };
  // The first round compiles GPU shaders and warms caches.
  double r = round(64, 2);
  if (r >= 0) r = round(128, 12);
  llama_batch_ext_free(b);
  llama_free(c);
  llama_model_free(m);
  return r;
}

int gpu_bench_main(int argc, char **argv) {
  if (argc != 4) return 2;
#ifdef _WIN32
  // Windows has no timeout program, so the comparison limits itself.
  std::thread([] {
    std::this_thread::sleep_for(std::chrono::seconds(180));
    _exit(124);
  }).detach();
#endif
  llama_log_set([](ggml_log_level, const char *, void *) {}, nullptr);
  if (const char *dir = std::getenv("MATRIXCHAT_SHADER_CACHE"); !dir || !*dir) {
    const char *home = std::getenv("HOME");
    const char *xdg = std::getenv("XDG_DATA_HOME");
    std::string root = xdg && *xdg ? xdg : std::string(home && *home ? home : ".") + "/.local/share";
    use_shader_cache(root + "/matrixchat/shader-cache");
  }
  llama_backend_init();
  std::string model = argv[2];
  int threads = std::atoi(argv[3]);
  threads = model_threads(threads);
  set_gpu_layers(-1);
  int layers = gpu_layers_for(model);
  if (!layers) {
    std::printf("\nDANBENCH none\n");
    std::fflush(stdout);
    _exit(0);
  }
  double g = time_model(model, layers, threads);
  if (g < 0) {
    std::printf("\nDANBENCH fail\n");
    std::fflush(stdout);
    _exit(1);
  }
  double c = time_model(model, 0, threads);
  if (c < 0) _exit(1);
  std::printf("\nDANBENCH %.1f %.1f %s\n", g, c, gpu_name().c_str());
  std::fflush(stdout);
  _exit(0);
}

static std::atomic<int> bench_pid{0};
static std::atomic<bool> benching{false}, stopping{false};
bool gpu_benching() { return benching; }
void stop_gpu_bench() {
  stopping = true;
  if (int p = bench_pid) kill(p, SIGTERM);
}

GpuBench gpu_bench(const std::string &model, int threads) {
  GpuBench b;
  char buf[4096] = {0};
  ssize_t n = readlink("/proc/self/exe", buf, sizeof buf - 1);
  if (n <= 0) return b;
  std::string exe(buf, n), out;
  if (exe.size() > 10 && exe.compare(exe.size() - 10, 10, " (deleted)") == 0) exe.resize(exe.size() - 10);
  std::vector<std::string> args = {exe, "--gpu-bench", model, std::to_string(threads)};
  std::string t = find_program("timeout");
  if (!t.empty()) args.insert(args.begin(), {t, "-k", "5", "180"});
  int rc = capture(args, out, &bench_pid);
  size_t at = out.rfind("DANBENCH ");
  if (at != std::string::npos && out.compare(at + 9, 4, "none") == 0) b.none = true;
  if (rc != 0 || at == std::string::npos) return b;
  std::istringstream in(out.substr(at + 9));
  if (!(in >> b.gpu_ms >> b.cpu_ms) || b.gpu_ms <= 0 || b.cpu_ms <= 0) return b;
  std::getline(in, b.device);
  b.device = trim(b.device);
  b.ok = true;
  b.faster = b.gpu_ms < b.cpu_ms * 0.9;
  return b;
}

bool load_bench(const std::string &file, const std::string &key, GpuBench &b) {
  std::ifstream f(file);
  for (std::string l; std::getline(f, l);) {
    size_t t = l.find('\t');
    if (t == std::string::npos || l.compare(0, t, key) != 0) continue;
    std::istringstream in(l.substr(t + 1));
    int ok = 0, fast = 0;
    in >> ok >> fast >> b.gpu_ms >> b.cpu_ms;
    std::getline(in, b.device);
    b.device = trim(b.device);
    b.ok = ok, b.faster = fast;
    return true;
  }
  return false;
}

void save_bench(const std::string &file, const std::string &key, const GpuBench &b) {
  std::vector<std::string> keep;
  std::ifstream f(file);
  for (std::string l; std::getline(f, l);)
    if (l.compare(0, key.size() + 1, key + "\t") != 0) keep.push_back(l);
  f.close();
  if (keep.size() > 30) keep.erase(keep.begin(), keep.end() - 30);
  std::ofstream o(file, std::ios::trunc);
  for (auto &l : keep) o << l << '\n';
  o << key << '\t' << (int)b.ok << ' ' << (int)b.faster << ' ' << b.gpu_ms << ' ' << b.cpu_ms << ' ' << b.device << '\n';
}

static std::mutex auto_mu;
static std::string auto_cache;

void set_gpu_auto(const std::string &cache) {
  std::lock_guard<std::mutex> l(auto_mu);
  auto_cache = cache;
}

void use_shader_cache(const std::string &dir) {
  if (!dir.empty()) setenv("MATRIXCHAT_SHADER_CACHE", dir.c_str(), 1);
}
bool gpu_auto() {
  std::lock_guard<std::mutex> l(auto_mu);
  return !auto_cache.empty();
}

static std::string bench_key(const std::string &model) {
  struct stat st {};
  stat(model.c_str(), &st);
  return gpu_backend() + "|" + base_name(model) + "|" + std::to_string((long long)st.st_size);
}

std::string choose_gpu(const std::string &model, int threads) {
  std::string cache;
  {
    std::lock_guard<std::mutex> l(auto_mu);
    cache = auto_cache;
  }
  if (cache.empty() || gpu_backend().empty()) return "";
  std::string key = bench_key(model), msg;
  GpuBench b;
  if (!load_bench(cache, key, b)) {
    benching = true;
    b = gpu_bench(model, threads);
    benching = false;
    if (stopping) return "";
    save_bench(cache, key, b);
    char buf[64];
    if (b.none) msg = "No usable GPU was found for this model, so DAN stays on the CPU.";
    else if (!b.ok) msg = "The GPU could not run this model, so DAN stays on the CPU.";
    else if (b.faster) {
      std::snprintf(buf, sizeof buf, "%.1fx", b.cpu_ms / b.gpu_ms);
      msg = "Using the GPU " + b.device + ", which is " + buf + " faster than the CPU. /gpu off turns this off.";
    } else msg = "The CPU is as fast as the GPU " + b.device + " for this model, so DAN stays on the CPU.";
  }
  if (gpu_auto()) set_gpu_layers(b.ok && b.faster ? -1 : 0);
  return msg;
}

void gpu_failed(const std::string &model) {
  std::string cache;
  {
    std::lock_guard<std::mutex> l(auto_mu);
    cache = auto_cache;
  }
  set_gpu_layers(0);
  if (cache.empty()) return;
  GpuBench b;
  load_bench(cache, bench_key(model), b);
  b.ok = b.faster = false;
  save_bench(cache, bench_key(model), b);
}
