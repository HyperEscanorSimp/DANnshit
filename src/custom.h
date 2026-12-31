#pragma once
#include "models.h"
#include "specs.h"

#include <map>
#include <set>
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
  bool spellchecked = false;
};

// Misspelled words and the spellchecker's suggestions for them.
using Spelling = std::map<std::string, std::vector<std::string>>;
// Asks the system spellchecker (Windows, or Hunspell/Aspell on Linux) about each word. False if there is none.
bool spell_suggest(const std::vector<std::string> &words, Spelling &out);
// Fixes spelling, capitals and stray spaces. Text that looks like code is returned unchanged.
// `seen` collects the words worth spellchecking.
std::string autocorrect(const std::string &text, const Spelling &spelling = {}, std::set<std::string> *seen = nullptr);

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
  // Keeps or drops one rated example, never storing it twice. Returns the number of examples, or -1 if it could not be saved.
  int rate(const std::string &name, const Sample &s, bool keep) const;
};
std::string custom_name(const std::string &text);
// "owner/repo" from that or a Hugging Face dataset page link, or "".
std::string dataset_repo(const std::string &text);
// The GGUF in a model repo best suited to training, or "".
std::string training_gguf(const std::vector<RepoFile> &files);
// The data file in a dataset repo most likely to be its training data, or "".
std::string data_file(const std::vector<RepoFile> &files);
// Turns a Hugging Face dataset file link into its download link and sets `file` to a local name, or returns "".
std::string dataset_link(const std::string &link, std::string &file);
std::vector<Sample> load_samples(const std::string &file);

// The /custom arguments for a plain-text request about custom AIs, or "".
std::string custom_request(const std::string &text);
