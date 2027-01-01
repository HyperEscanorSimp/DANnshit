// A Unix-shaped subset of std::filesystem over Win32, so shared code keeps
// seeing "/"-separated paths.
#pragma once
#include <cstdint>
#include <memory>
#include <string>
#include <system_error>
#include <vector>

namespace std {
namespace danfs {

class path {
  std::string s_;

 public:
  path() = default;
  path(const std::string &s) : s_(s) {}
  path(const char *s) : s_(s) {}
  const std::string &string() const { return s_; }
  const std::string &generic_string() const { return s_; }
  const std::string &native() const { return s_; }
  const char *c_str() const { return s_.c_str(); }
  operator const std::string &() const { return s_; }
  bool empty() const { return s_.empty(); }
  path parent_path() const;
  path filename() const;
  path stem() const;
  path extension() const;
  path root_path() const { return !s_.empty() && s_[0] == '/' ? path("/") : path(); }
  path lexically_normal() const;
  friend path operator/(const path &a, const path &b) {
    if (b.s_.empty()) return a;
    if (a.s_.empty() || b.s_[0] == '/') return b;
    return path(a.s_.back() == '/' ? a.s_ + b.s_ : a.s_ + "/" + b.s_);
  }
  friend bool operator==(const path &a, const path &b) { return a.s_ == b.s_; }
  friend bool operator!=(const path &a, const path &b) { return a.s_ != b.s_; }
  friend bool operator<(const path &a, const path &b) { return a.s_ < b.s_; }
};

enum class copy_options { none = 0, overwrite_existing = 1, recursive = 2, copy_symlinks = 4 };
inline copy_options operator|(copy_options a, copy_options b) { return (copy_options)((int)a | (int)b); }
enum class directory_options { none = 0, skip_permission_denied = 2 };
struct file_status {
  int kind = 0;
};
file_status symlink_status(const path &p, std::error_code &ec);
inline bool exists(file_status s) { return s.kind != 0; }
bool exists(const path &p, std::error_code &ec);
bool is_directory(const path &p, std::error_code &ec);
bool is_regular_file(const path &p, std::error_code &ec);
bool is_symlink(const path &p, std::error_code &ec);
bool is_empty(const path &p, std::error_code &ec);
bool equivalent(const path &a, const path &b, std::error_code &ec);
uintmax_t file_size(const path &p, std::error_code &ec);
bool create_directories(const path &p, std::error_code &ec);
bool remove(const path &p, std::error_code &ec);
bool remove(const path &p);
uintmax_t remove_all(const path &p, std::error_code &ec);
void rename(const path &a, const path &b, std::error_code &ec);
bool copy_file(const path &a, const path &b, copy_options o, std::error_code &ec);
inline bool copy_file(const path &a, const path &b, std::error_code &ec) { return copy_file(a, b, copy_options::none, ec); }
void copy(const path &a, const path &b, copy_options o, std::error_code &ec);
void create_hard_link(const path &a, const path &b, std::error_code &ec);
void create_symlink(const path &a, const path &b, std::error_code &ec);
path read_symlink(const path &p, std::error_code &ec);
path absolute(const path &p, std::error_code &ec);
inline path absolute(const path &p) {
  std::error_code ec;
  return absolute(p, ec);
}
path weakly_canonical(const path &p, std::error_code &ec);
path relative(const path &p, const path &base, std::error_code &ec);

// Throwing forms.
inline void check(const std::error_code &ec) {
  if (ec) throw std::system_error(ec);
}
#define DAN_FS1(R, F) \
  inline R F(const path &p) { std::error_code ec; R r = F(p, ec); check(ec); return r; }
DAN_FS1(bool, exists)
inline bool is_directory(const path &p) { std::error_code ec; return is_directory(p, ec); }
inline bool is_regular_file(const path &p) { std::error_code ec; return is_regular_file(p, ec); }
inline bool is_symlink(const path &p) { std::error_code ec; return is_symlink(p, ec); }
DAN_FS1(uintmax_t, file_size)
DAN_FS1(bool, create_directories)
DAN_FS1(uintmax_t, remove_all)
DAN_FS1(path, weakly_canonical)
#undef DAN_FS1
inline path relative(const path &p, const path &base) {
  std::error_code ec;
  path r = relative(p, base, ec);
  check(ec);
  return r;
}
inline void rename(const path &a, const path &b) { std::error_code ec; rename(a, b, ec); check(ec); }
inline bool copy_file(const path &a, const path &b, copy_options o = copy_options::none) {
  std::error_code ec;
  bool r = copy_file(a, b, o, ec);
  check(ec);
  return r;
}

class directory_entry {
  danfs::path p_;

 public:
  directory_entry() = default;
  explicit directory_entry(danfs::path p) : p_(std::move(p)) {}
  const danfs::path &path() const { return p_; }
  bool is_directory(std::error_code &ec) const { return danfs::is_directory(p_, ec); }
  bool is_regular_file(std::error_code &ec) const { return danfs::is_regular_file(p_, ec); }
  bool is_symlink(std::error_code &ec) const { return danfs::is_symlink(p_, ec); }
  uintmax_t file_size(std::error_code &ec) const { return danfs::file_size(p_, ec); }
};

std::vector<std::string> list_dir(const std::string &dir, std::error_code &ec);

class directory_iterator {
  std::shared_ptr<std::vector<directory_entry>> v_;
  size_t i_ = 0;

 public:
  directory_iterator() = default;
  directory_iterator(const path &p, std::error_code &ec);
  const directory_entry &operator*() const { return (*v_)[i_]; }
  const directory_entry *operator->() const { return &(*v_)[i_]; }
  directory_iterator &increment(std::error_code &ec) {
    ec.clear();
    if (++i_ >= v_->size()) v_.reset(), i_ = 0;
    return *this;
  }
  directory_iterator &operator++() {
    std::error_code ec;
    return increment(ec);
  }
  bool operator==(const directory_iterator &o) const { return v_ == o.v_ && i_ == o.i_; }
  bool operator!=(const directory_iterator &o) const { return !(*this == o); }
};
inline directory_iterator begin(directory_iterator i) { return i; }
inline directory_iterator end(directory_iterator) { return {}; }

class recursive_directory_iterator {
  struct Level {
    std::vector<directory_entry> v;
    size_t i = 0;
  };
  std::shared_ptr<std::vector<Level>> st_;
  bool skip_ = true;
  void enter(const path &p, std::error_code &ec);

 public:
  recursive_directory_iterator() = default;
  recursive_directory_iterator(const path &p, directory_options o, std::error_code &ec);
  const directory_entry &operator*() const { return st_->back().v[st_->back().i]; }
  const directory_entry *operator->() const { return &**this; }
  int depth() const { return (int)st_->size() - 1; }
  void disable_recursion_pending() { skip_ = true; }
  recursive_directory_iterator &increment(std::error_code &ec);
  bool operator==(const recursive_directory_iterator &o) const { return st_ == o.st_; }
  bool operator!=(const recursive_directory_iterator &o) const { return !(*this == o); }
};

}  // namespace danfs
}  // namespace std

#ifndef DAN_WIN_IMPL
#define filesystem danfs
#endif
