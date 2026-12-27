#pragma once
#include "tools.h"

#include <string>
#include <vector>

struct Backup {
  std::string dir, path, when;
};

// Opt-in permissions that let some file actions run without confirmation. Off by default.
struct Permissions {
  std::string config_dir, data_dir;
  bool create_dirs = false;
  std::vector<std::string> dirs;  // canonical granted directories

  void load(const std::string &config, const std::string &data);
  void save();
  // Grants a directory. Returns "" on success or the reason it was refused.
  std::string grant(const std::string &path);
  bool revoke(const std::string &which);  // 1-based index, path, or "all"
  // If the action may run unconfirmed, rewrites it to canonical paths and returns true.
  bool approve(Action &act) const;
  void log(const std::string &source, const Action &act, const std::string &result) const;
  std::string recent(int count) const;
  // Saves a copy of a file an action is about to change or delete. Returns "" or an error.
  std::string backup(const Action &act) const;
  std::vector<Backup> backups() const;  // newest first
  // Puts a backup back in its original place. Returns "" or an error.
  std::string restore(const Backup &b) const;

 private:
  bool touches_app(const std::string &p) const;
  bool granted(const std::string &p) const;
};

// Resolves symlinks and `..` in an absolute path. Returns "" if it cannot be resolved.
std::string canonical_path(const std::string &path);
