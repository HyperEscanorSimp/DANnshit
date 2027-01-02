#pragma once
#include <atomic>
#include <cstdint>
#include <functional>
#include <string>
#include <thread>
#include <vector>

struct CatalogModel {
  const char *name, *size, *url;
};

extern const std::vector<CatalogModel> kCatalog;

std::string models_dir(const std::string &data_dir);
std::vector<std::string> list_models(const std::string &data_dir);
// Finds the installed model a name or 1-based number refers to. Returns -1 with `error` if none or several match.
int find_model(const std::vector<std::string> &models, const std::string &query, std::string &error);
// The one installed model, other than `current`, that a chat message names, or -1.
int mentioned_model(const std::vector<std::string> &models, const std::string &text, const std::string &current);
// Whether a chat message asks for a named model that is not installed.
bool names_missing_model(const std::vector<std::string> &models, const std::string &text);
// Whether a chat message asks to switch models.
bool asks_model_switch(const std::string &text, const std::vector<std::string> &models);
std::string real_path(const std::string &p);
std::string base_name(const std::string &p);
std::string file_size(const std::string &p);
bool is_gguf(const std::string &p);
// Returns the file name for an https .gguf URL, or "" if the URL is unusable.
std::string url_model_name(const std::string &url);
struct RepoFile {
  std::string path;
  int64_t size;
};
// Normalizes "owner/name" or a huggingface.co URL; returns "" if invalid.
std::string hf_repo_id(const std::string &s);
// Lists the .gguf files in a public Hugging Face repository, or every file for "datasets/owner/name".
// `checkpoints` also lists .safetensors files, for image models.
std::vector<RepoFile> hf_list(const std::string &repo, std::string &error, bool checkpoints = false);
std::string hf_file_url(const std::string &repo, const std::string &path);
struct RepoHit {
  std::string id;
  int64_t downloads;
};
// Public GGUF repositories whose name matches `words`, most downloaded first.
std::vector<RepoHit> hf_search(const std::string &words, std::string &error);
// Takes a size limit such as "under 2gb" out of search words, returning it in bytes, or 0 for none.
int64_t take_size_limit(std::string &words);
std::string human_size(double bytes);

// Finds a program on PATH, or "".
std::string find_program(const char *name);
// Runs a program and captures its output. Returns its exit code.
int capture(const std::vector<std::string> &args, std::string &out, std::atomic<int> *pid = nullptr);
// Like capture, and passes each chunk of output to `seen` as it arrives.
int capture_live(const std::vector<std::string> &args, std::string &out, std::atomic<int> *pid,
                 const std::function<void(const std::string &)> &seen);
// Opens a desktop file chooser; returns "" if cancelled or unavailable.
bool has_file_picker();
std::string pick_model_file();

// Fetches a small https resource, retrying briefly after network trouble. Returns curl's exit code.
int fetch_url(const std::string &url, int seconds, std::string &out);

// Downloads a file to `dest`.part, resumes it after interruptions, and checks it before saving it as `dest`.
class Download {
 public:
  ~Download();
  void start(const std::string &url, const std::string &dest);
  void cancel();
  bool active() const { return active_; }
  bool finished() const { return done_; }
  // Joins the worker. Returns the saved path, or "" with `error` set.
  std::string finish(std::string &error);
  std::string progress() const;

 private:
  void run(std::string url);
  int exec(const std::vector<std::string> &args, std::string &out);
  bool wait(int seconds);
  std::string sha256(const std::string &path);
  std::thread thread_;
  std::atomic<bool> active_{false}, done_{false}, cancelled_{false}, checking_{false};
  std::atomic<int> pid_{0}, retry_{0};
  std::atomic<int64_t> total_{0};
  std::string dest_, error_;
};
