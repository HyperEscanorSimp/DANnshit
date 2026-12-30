#pragma once
#include "mediagen.h"

#include <atomic>
#include <string>

// Fine-tunes a copy of `base` on a formatted dataset and writes a new model to `out`.
// Runs in a child process. Returns "" or an error; `result` describes the outcome.
std::string train_model(const std::string &base, const std::string &data, const std::string &out, const std::string &system, bool gpu, int threads,
                        std::atomic<int> *pid, const std::atomic<bool> &cancel, GenProgress &progress, std::string &result, bool longer = false);
// The child side of train_model: matrixchat --train base data out gpu threads system.
int train_main(int argc, char **argv);
// Whether a GPU with room to train `base` is available.
bool can_train_on_gpu(const std::string &base);
// Approximate RAM in bytes needed to train `base`.
long long train_memory(const std::string &base);
