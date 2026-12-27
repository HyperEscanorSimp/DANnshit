#pragma once
#include <atomic>
#include <cstdint>
#include <string>
#include <thread>
#include <vector>

struct CatalogModel {
  const char *name, *size, *url;
};

extern const std::vector<CatalogModel> kCatalog;

std::string models_dir(const std::string &data_dir);
std::vector<std::string> list_models(const std::string &data_dir);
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
// Lists the .gguf files in a public Hugging Face repository.
std::vector<RepoFile> hf_list(const std::string &repo, std::string &error);
std::string hf_file_url(const std::string &repo, const std::string &path);
std::string human_size(double bytes);

// Opens a desktop file chooser; returns "" if cancelled or unavailable.
bool has_file_picker();
std::string pick_model_file();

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
  std::thread thread_;
  std::atomic<bool> active_{false}, done_{false}, cancelled_{false};
  std::atomic<int> pid_{0};
  std::atomic<int64_t> total_{0};
  std::string dest_, error_;
};
