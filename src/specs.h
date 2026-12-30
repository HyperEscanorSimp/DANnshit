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
// The processor's model name (Linux only), or "" when the system does not report one.
std::string cpu_model();
// The largest model file that fits these specs.
int64_t model_budget(const Specs &s);
// Picks the GGUF file that best fits `s`. Returns -1 with `why` if none fits.
int best_gguf(const std::vector<RepoFile> &files, const Specs &s, std::string &why);
// The owner/repo named in a chat message about Hugging Face, or "".
std::string mentioned_repo(const std::string &text);

// A recommended model for upgrading.
struct Candidate {
  const char *name, *url, *proj;  // proj is the vision projector, or nullptr
  int mb;                         // total download size
};

const std::vector<Candidate> &chat_ladder();
const std::vector<Candidate> &vision_ladder();
const std::vector<Candidate> &voice_ladder();
const std::vector<Candidate> &image_ladder();
const std::vector<Candidate> &video_ladder();
const std::vector<Candidate> &audio_ladder();
// The largest file of a ladder that fits `s`.
int64_t ladder_budget(const std::vector<Candidate> &ladder, const Specs &s);
// The image model to suggest for `s`, or -1.
int suggest_image(const Specs &s);
// The candidate to suggest for `s` from a ladder ordered smallest first, or -1.
int suggest_model(const std::vector<Candidate> &ladder, const Specs &s);
// Maps a plain-text request about add-ons or model suggestions to /addons arguments.
// Returns false when the text is something else.
bool addon_request(const std::string &text, std::string &arg);
// The best candidate that fits `s` and improves on the model at `current`. Returns -1 if none.
int best_upgrade(const std::vector<Candidate> &ladder, const Specs &s, const std::string &current, int64_t current_size);

// A plain-text request to add or switch a model.
struct ModelRequest {
  std::string kind;    // text, vision, voice, image, video or audio
  std::string target;  // a name, owner/repo, https link or local path, or "" for none
  std::string extra;   // a second link or path, such as a projector
  bool add = false;    // the user asked to add or download
  bool typed = false;  // the user named the model type
};
bool model_request(const std::string &text, ModelRequest &r);
// Up to `n` candidates of a ladder that fit `s`, best first.
std::vector<int> suggest_models(const std::vector<Candidate> &ladder, const Specs &s, size_t n = 3);
// The projector file that goes with a model in the same repository, or -1.
int pick_projector(const std::vector<RepoFile> &files);
