#pragma once
#include <string>

// The GPU backend this build includes ("vulkan" or "cuda"), or "".
std::string gpu_backend();
// A description of the GPU llama.cpp can use, or "" if none.
std::string gpu_device();
// The GPU's name, or "".
std::string gpu_name();
// Chooses how many layers to put on the GPU: 0 for none, -1 for as many as fit.
void set_gpu_layers(int layers);
int gpu_layers();
// Layers to offload for a model file, given the GPU's free memory.
int gpu_layers_for(const std::string &model);
// The device list for a model with `layers` on the GPU; an empty list keeps it on the CPU.
struct ggml_backend_device **gpu_devices(int layers);

// Whether this computer has a GPU with a Vulkan driver, found without loading any driver.
bool gpu_present();

// The result of comparing the GPU with the CPU for one model.
struct GpuBench {
  bool ok = false;
  bool faster = false;
  bool none = false;  // no usable GPU, or too little GPU memory
  double gpu_ms = 0, cpu_ms = 0;
  std::string device;
};
// Runs in a child process: matrixchat --gpu-bench <model> <threads>.
int gpu_bench_main(int argc, char **argv);
// Benchmarks in a child process, so a GPU driver crash cannot take DAN down.
GpuBench gpu_bench(const std::string &model, int threads);
bool gpu_benching();
// Stops a running benchmark when DAN closes.
void stop_gpu_bench();
// In automatic mode, chooses the GPU for each chat model only when it is faster than the CPU.
// `cache` is the file that keeps results; "" turns automatic mode off.
void set_gpu_auto(const std::string &cache);
// Folder for compiled Vulkan shaders, so the next GPU launch can reuse them.
void use_shader_cache(const std::string &dir);
// Picks the device for a chat model in automatic mode. Returns a message for the user, or "".
std::string choose_gpu(const std::string &model, int threads);
// Records that the GPU failed with `model`, so automatic mode stays on the CPU for it.
void gpu_failed(const std::string &model);
// Whether the GPU is being chosen automatically.
bool gpu_auto();
// Cached results, one line per model.
bool load_bench(const std::string &file, const std::string &key, GpuBench &b);
void save_bench(const std::string &file, const std::string &key, const GpuBench &b);
