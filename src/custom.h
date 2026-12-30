#pragma once
#include "specs.h"

#include <string>
#include <vector>

// One training example. An empty prompt means plain text to learn from.
struct Sample {
  std::string system, prompt, answer;
};

struct Dataset {
  std::string format;  // what was detected
  std::vector<Sample> samples;
  std::string error;
};

// Fixes common typos, capitals and stray spaces. Text that looks like code is returned unchanged.
std::string autocorrect(const std::string &text);

// Reads a dataset file or folder, detects its structure and autocorrects the examples. The original is only read.
Dataset read_dataset(const std::string &path);
// Detects the structure of dataset text. `ext` is a lowercase file extension hint.
Dataset parse_dataset(const std::string &text, const std::string &ext = "");

// Small English instruct models that can be fine-tuned.
const std::vector<Candidate> &base_models();
// Why a GGUF model cannot be fine-tuned, or "".
std::string untrainable(const std::string &model);

struct CustomAI {
  std::string name, base, model;  // model is the trained GGUF, or "" before training
  std::string sources, result;
  int samples = 0;
};

// Custom AIs are kept in data_dir/custom/<name>/.
struct CustomAIs {
  std::string dir;
  std::vector<CustomAI> list() const;
  bool get(const std::string &name, CustomAI &out) const;
  void save(const CustomAI &c) const;
  bool remove(const std::string &name) const;
  std::string path(const std::string &name) const { return dir + "/" + name; }
  // Appends formatted samples to a custom AI's own copy of its data.
  bool add(const std::string &name, const std::vector<Sample> &s) const;
  void clear(const std::string &name) const;
};
std::string custom_name(const std::string &text);
// Turns a Hugging Face dataset file link into its download link and sets `file` to a local name, or returns "".
std::string dataset_link(const std::string &link, std::string &file);
std::vector<Sample> load_samples(const std::string &file);

// The /custom arguments for a plain-text request about custom AIs, or "".
std::string custom_request(const std::string &text);
