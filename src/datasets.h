#pragma once
#include "custom.h"

#include <cstdint>
#include <string>
#include <vector>

// One dataset DAN can list, name, attach or delete.
struct DatasetInfo {
  std::string id;     // on-disk name, or "formatted-<ai>" for a custom AI's formatted copy
  std::string name;   // friendly name
  std::string path;   // file or folder
  std::string kind;   // web, epub, file, folder, formatted, reference
  std::vector<std::string> used_by;
  int items = 0;
  std::uintmax_t bytes = 0;
  bool owned = true;  // true when the files live in DAN's datasets folder
  bool formatted = false;
  bool unused() const { return used_by.empty(); }
};

// Datasets kept in data_dir/datasets/, plus each custom AI's formatted copy.
struct Datasets {
  std::string dir;
  CustomAIs *customs = nullptr;

  std::vector<DatasetInfo> list() const;
  bool find(const std::string &key, DatasetInfo &out) const;
  // Records that `ai` uses the dataset at `path`. Creates the catalog if needed.
  void note(const std::string &path, const std::string &ai);
  // Drops `ai` from every dataset. Call after the custom AI is gone.
  void forget_ai(const std::string &ai);
  // Moves a custom AI's formatted examples into the datasets folder so they survive deletion.
  std::string keep_formatted(const std::string &ai);
  // Gives a dataset a friendly name and updates custom AI source lists.
  std::string rename(const std::string &key, const std::string &new_name);
  // Deletes an owned dataset, or forgets a reference to a file outside DAN's folder.
  std::string remove(const std::string &key);
  // Deletes owned datasets that only `ai` used. Shared datasets and outside files stay.
  std::string remove_owned_for(const std::string &ai);
};
