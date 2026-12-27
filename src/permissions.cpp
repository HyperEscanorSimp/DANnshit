#include "permissions.h"
#include "store.h"

#include <algorithm>
#include <cerrno>
#include <cstdio>
#include <cstdlib>
#include <ctime>
#include <filesystem>
#include <fstream>
#include <sstream>
#include <sys/stat.h>

namespace fs = std::filesystem;
using std::string;

static bool within(const string &p, const string &dir) {
  if (p.empty() || dir.empty()) return false;
  if (dir == "/") return true;
  return p == dir || (p.size() > dir.size() && p.compare(0, dir.size(), dir) == 0 && p[dir.size()] == '/');
}

static bool same_file(const string &a, const string &b) {
  struct stat x, y;
  return stat(a.c_str(), &x) == 0 && stat(b.c_str(), &y) == 0 && x.st_dev == y.st_dev && x.st_ino == y.st_ino;
}

// True if `dir` is `p` or one of its ancestors, including through bind mounts.
static bool covers(const string &dir, const string &p) {
  if (within(p, dir)) return true;
  for (fs::path q = p;; q = q.parent_path()) {
    if (same_file(q.string(), dir)) return true;
    if (q == q.root_path() || q.empty()) return false;
  }
}

static string user_path(const string &in) {
  string e = expand_path(trim(in));
  if (e.empty()) return "";
  if (e[0] == '/') return e;
  const char *h = getenv("HOME");
  if (!h || h[0] != '/') return "";
  return string(h) + "/" + e;
}

string canonical_path(const string &path) {
  if (path.empty() || path[0] != '/' || path.find('\0') != string::npos) return "";
  std::vector<string> todo;
  auto push = [&](const string &s) {
    std::vector<string> parts;
    std::stringstream ss(s);
    string part;
    while (std::getline(ss, part, '/'))
      if (!part.empty() && part != ".") parts.push_back(part);
    todo.insert(todo.end(), parts.rbegin(), parts.rend());
  };
  push(path);
  string cur = "/";
  bool missing = false;
  int links = 0;
  while (!todo.empty()) {
    string part = todo.back();
    todo.pop_back();
    if (part == "..") {
      cur = fs::path(cur).parent_path().string();
      struct stat st;
      missing = lstat(cur.c_str(), &st) != 0;
      continue;
    }
    string next = cur == "/" ? "/" + part : cur + "/" + part;
    if (missing) {
      cur = next;
      continue;
    }
    struct stat st;
    if (lstat(next.c_str(), &st) != 0) {
      if (errno != ENOENT) return "";
      missing = true;
      cur = next;
      continue;
    }
    if (S_ISLNK(st.st_mode)) {
      if (++links > 40) return "";
      std::error_code ec;
      string target = fs::read_symlink(next, ec).string();
      if (ec || target.empty()) return "";
      struct stat t;
      if (stat(next.c_str(), &t) != 0) return "";  // dangling link
      if (target[0] == '/') cur = "/";
      push(target);
      continue;
    }
    cur = next;
  }
  return cur;
}

// The location of the directory entry itself, without following a final symlink.
static string entry_path(const string &path) {
  fs::path p = path;
  string name = p.filename().string();
  if (name.empty() || name == "." || name == "..") return canonical_path(path);
  string parent = canonical_path(p.parent_path().string());
  if (parent.empty()) return "";
  return parent == "/" ? "/" + name : parent + "/" + name;
}

bool Permissions::touches_app(const string &p) const {
  for (const string *d : {&config_dir, &data_dir}) {
    string app = canonical_path(fs::absolute(*d).string());
    if (app.empty() || covers(p, app) || covers(app, p)) return true;
  }
  return false;
}

void Permissions::load(const string &config, const string &data) {
  std::error_code ec;
  config_dir = fs::absolute(config, ec).string();
  data_dir = fs::absolute(data, ec).string();
  create_dirs = false;
  dirs.clear();
  std::ifstream f(config_dir + "/permissions");
  string line;
  while (std::getline(f, line)) {
    if (line == "create_dirs=1") create_dirs = true;
    else if (line.rfind("dir=", 0) == 0) {
      string d = line.substr(4);
      if (d.empty() || d[0] != '/' || canonical_path(d) != d || touches_app(d)) continue;
      if (std::find(dirs.begin(), dirs.end(), d) == dirs.end()) dirs.push_back(d);
    }
  }
}

void Permissions::save() {
  string p = config_dir + "/permissions";
  {
    std::ofstream f(p + ".tmp", std::ios::trunc);
    f << "create_dirs=" << (create_dirs ? 1 : 0) << "\n";
    for (auto &d : dirs) f << "dir=" << d << "\n";
  }
  std::rename((p + ".tmp").c_str(), p.c_str());
}

string Permissions::grant(const string &path) {
  string raw = user_path(path);
  if (raw.empty()) return "Give a directory to grant.";
  string d = canonical_path(raw);
  std::error_code ec;
  if (d.empty() || !fs::is_directory(d, ec)) return "No such directory: " + raw;
  for (unsigned char c : d)
    if (c < 0x20 || c == 0x7f) return "That directory name has unsupported characters.";
  if (touches_app(d)) return "Cannot grant " + d + ": it overlaps Matrix Chat's own config or data folder.";
  if (std::find(dirs.begin(), dirs.end(), d) != dirs.end()) return d + " is already granted.";
  dirs.push_back(d);
  save();
  return "";
}

bool Permissions::revoke(const string &which) {
  string w = trim(which);
  if (w.empty()) return false;
  if (lower(w) == "all") {
    bool any = !dirs.empty();
    dirs.clear();
    save();
    return any;
  }
  size_t i = dirs.size();
  if (w.size() <= 4 && w.find_first_not_of("0123456789") == string::npos) {
    i = (size_t)std::atoi(w.c_str()) - 1;
  } else {
    string raw = user_path(w), d = canonical_path(raw);
    for (size_t k = 0; k < dirs.size(); k++)
      if (dirs[k] == d || dirs[k] == raw) i = k;
  }
  if (i >= dirs.size()) return false;
  dirs.erase(dirs.begin() + i);
  save();
  return true;
}

bool Permissions::granted(const string &p) const {
  if (p.empty()) return false;
  for (auto &d : dirs) {
    if (!within(p, d)) continue;
    std::error_code ec;
    // A granted directory that was since replaced by a link no longer counts.
    if (canonical_path(d) != d || !fs::is_directory(d, ec) || touches_app(d)) continue;
    return !touches_app(p);
  }
  return false;
}

bool Permissions::approve(Action &act) const {
  if (!act.error.empty() || !act.argv.empty() || act.detach) return false;
  const string &t = act.tool;
  bool pair = t == "copy_file" || t == "move_file";
  bool entry = pair || t == "delete_file";
  bool single = t == "list_files" || t == "read_file" || t == "write_file" || t == "create_folder";
  if (!entry && !single) return false;
  if (dirs.empty() && !(create_dirs && t == "create_folder")) return false;

  string a = canonical_path(act.a);
  if (a.empty()) return false;
  if (t == "create_folder") {
    struct stat st;
    if (lstat(act.a.c_str(), &st) == 0) return false;
    bool ok = granted(a);
    if (!ok && create_dirs) {
      for (const string *d : {&config_dir, &data_dir}) {
        string app = canonical_path(fs::absolute(*d).string());
        if (app.empty() || covers(app, a)) return false;
      }
      ok = true;
    }
    if (!ok) return false;
    act.a = a;
    act.summary = "Create the folder " + a;
    return true;
  }
  if (!granted(a)) return false;
  if (entry) {
    string e = entry_path(act.a);
    if (!granted(e)) return false;
    if (pair) {
      string b = canonical_path(act.b);
      if (!granted(b)) return false;
      act.b = b;
      act.summary = (t == "copy_file" ? "Copy " : "Move ") + e + " to " + b;
    } else {
      act.summary = (act.summary.rfind("Delete the empty folder ", 0) == 0 ? "Delete the empty folder " : "Delete the file ") + e;
    }
    act.a = e;
    return true;
  }
  if (t == "write_file") {
    struct stat st;
    // Writing through a hard link could change a file outside the granted directory.
    if (stat(a.c_str(), &st) == 0 && (!S_ISREG(st.st_mode) || st.st_nlink > 1)) return false;
    act.summary = (act.summary.rfind("Overwrite", 0) == 0 ? "Overwrite the existing file " : "Create the new file ") + a +
                  " with:\n" + act.b;
  } else {
    act.summary = (t == "list_files" ? "List the contents of " : "Read the file ") + a;
  }
  act.a = a;
  return true;
}

void Permissions::log(const string &source, const Action &act, const string &result) const {
  time_t now = time(nullptr);
  struct tm tm;
  localtime_r(&now, &tm);
  char when[32];
  strftime(when, sizeof when, "%Y-%m-%d %H:%M:%S", &tm);
  string r = trim(result);
  if (r.size() > 300) r = r.substr(0, 300) + "...";
  std::ofstream f(data_dir + "/auto-actions.log", std::ios::app);
  string what = act.summary.size() > 300 ? act.summary.substr(0, 300) + "..." : act.summary;
  f << "\x1e" << when << " [" << source << "] " << what << "\n-> " << (r.empty() ? "Done." : r) << "\n";
}

string Permissions::recent(int count) const {
  std::ifstream f(data_dir + "/auto-actions.log");
  std::stringstream ss;
  ss << f.rdbuf();
  string all = ss.str();
  std::vector<string> entries;
  for (size_t b = all.find('\x1e'); b != string::npos;) {
    size_t e = all.find('\x1e', b + 1);
    entries.push_back(trim(all.substr(b + 1, e == string::npos ? string::npos : e - b - 1)));
    b = e;
  }
  string out;
  for (size_t i = entries.size() > (size_t)count ? entries.size() - count : 0; i < entries.size(); i++)
    out += (out.empty() ? "" : "\n\n") + entries[i];
  return out;
}
