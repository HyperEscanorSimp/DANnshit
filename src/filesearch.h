#pragma once
#include <atomic>
#include <cstdint>
#include <map>
#include <string>
#include <vector>

struct FileHit {
  std::string path, snippet, passage;
  int score = 0;
};

// Read-only local search over folders the user chose.
struct FileSearch {
  std::string config_dir, data_dir;
  std::vector<std::string> dirs;  // canonical folders

  void load(const std::string &config, const std::string &data);
  void save() const;
  // Adds a folder. Returns "" or why it was refused.
  std::string add(const std::string &path);
  bool remove(const std::string &which);
  // Finds the best matching passages. Extracted text is kept only in memory.
  std::vector<FileHit> search(const std::string &query, int &scanned, const std::atomic<bool> *cancel = nullptr);

 private:
  struct Entry {
    int64_t mtime = 0, size = 0;
    std::string text, low;
  };
  std::map<std::string, Entry> cache_;
};

// The query in a chat message that asks to search the user's files or notes, or "".
std::string files_query(const std::string &text);
std::string pick_folder();
