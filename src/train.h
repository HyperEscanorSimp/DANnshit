#pragma once
#include "mediagen.h"

#include <atomic>
#include <string>

// Fine-tunes a copy of `base` on a formatted dataset and writes a new model to `out`.
// Runs in a child process. Returns "" or an error; `result` describes the outcome.
std::string train_model(const std::string &base, const std::string &data, const std::string &out, const std::string &system, bool gpu, int threads,
                        std::atomic<int> *pid, const std::atomic<bool> &cancel, GenProgress &progress, std::string &result, bool longer = false,
                        int layers = 0);
// The child side of train_model: matrixchat --train base data out gpu threads system layers long|short.
int train_main(int argc, char **argv);
// Whether a GPU with room to train `base` is available.
bool can_train_on_gpu(const std::string &base);
// Approximate RAM in bytes needed to train `base`. `layers` of 0 means the usual number of trained layers.
long long train_memory(const std::string &base, int layers = 0);
// How many layers can be trained within `free` bytes, up to the usual number; 0 if not even one fits.
int train_layers(const std::string &base, long long free);
