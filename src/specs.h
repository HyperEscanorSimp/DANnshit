#pragma once
#include "models.h"

#include <cstdint>
#include <string>
#include <vector>

// What this computer can comfortably run.
struct Specs {
  int64_t ram_total = 0, ram_free = 0, disk_free = 0;
  int cpus = 1;
  bool avx2 = false;
};

Specs read_specs(const std::string &data_dir);
std::string describe_specs(const Specs &s);
// The largest model file that fits these specs.
int64_t model_budget(const Specs &s);
// Picks the GGUF file that best fits `s`. Returns -1 with `why` if none fits.
int best_gguf(const std::vector<RepoFile> &files, const Specs &s, std::string &why);
// The owner/repo named in a chat message about Hugging Face, or "".
std::string mentioned_repo(const std::string &text);
