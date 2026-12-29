#pragma once
#include "specs.h"

#include <atomic>
#include <string>
#include <vector>

// The family and version read from a model name, such as qwen 3.5.
struct ModelFamily {
  std::string name;     // lowercase family, such as "qwen"
  std::string label;    // the family as written, such as "Qwen"
  std::string variant;  // distinguishing words, such as "vl" or "coder"
  std::vector<int> version;
  double params = 0;  // billions of parameters named in the model, or 0
  std::string text() const;
};
ModelFamily model_family(const std::string &model);
// Whether `b` is a newer version of the same family as `a`.
bool newer_in_family(const ModelFamily &a, const ModelFamily &b);

struct Upgrade {
  std::string name, url, proj, path;  // path is set for an installed model
  int64_t bytes = 0;
  ModelFamily family;
};

struct UpgradeSearch {
  std::vector<Upgrade> found;  // newest first
  std::string newest;          // the newest version seen, even if it does not fit
  std::string error;
};

// Finds newer versions of `current`'s family that fit `s`.
UpgradeSearch find_upgrades(const std::string &kind, const std::string &current, const ModelFamily &family, const Specs &s,
                            const std::vector<Upgrade> &known, const std::atomic<bool> &cancel);
// The model name stored in a GGUF file, or "".
std::string gguf_name(const std::string &model);

// A faster file of the same model, or empty when none has similar quality.
struct Faster {
  std::string name, url, path, error;
  int64_t bytes = 0;
};
// `current` is the loaded file name, `path` its location, and `bytes` its size.
Faster find_faster(const std::string &current, const std::string &path, const ModelFamily &family, int64_t bytes,
                   const std::vector<Upgrade> &known, const std::atomic<bool> &cancel);
