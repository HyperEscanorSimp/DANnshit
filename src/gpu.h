#pragma once
#include <string>

// The GPU backend this build includes ("vulkan" or "cuda"), or "".
std::string gpu_backend();
// A description of the GPU llama.cpp can use, or "" if none.
std::string gpu_device();
// Chooses how many layers to put on the GPU: 0 for none, -1 for as many as fit.
void set_gpu_layers(int layers);
int gpu_layers();
// Layers to offload for a model file, given the GPU's free memory.
int gpu_layers_for(const std::string &model);
