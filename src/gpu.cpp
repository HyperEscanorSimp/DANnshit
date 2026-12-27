#include "gpu.h"

#include "models.h"

#include "ggml-backend.h"
#include "gguf.h"

#include <algorithm>
#include <atomic>
#include <cstring>
#include <sys/stat.h>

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
