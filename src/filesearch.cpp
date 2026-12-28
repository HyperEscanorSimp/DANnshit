#include "filesearch.h"

#include "models.h"
#include "permissions.h"
#include "store.h"
#include "upload.h"

#include <algorithm>
#include <cctype>
#include <cstdio>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <initializer_list>
#include <set>
#include <sstream>
#include <sys/stat.h>

namespace fs = std::filesystem;
using std::string;

static bool within(const string &p, const string &d) {
  return !d.empty() && (p == d || (p.size() > d.size() && p.compare(0, d.size(), d) == 0 && p[d.size()] == '/'));
}

static string user_dir(const string &in) {
  string e = expand_path(trim(in));
  if (e.empty()) return "";
  if (e[0] != '/') {
    const char *h = getenv("HOME");
    if (!h || h[0] != '/') return "";
    e = string(h) + "/" + e;
  }
  return canonical_path(e);
}

static string refusal(const FileSearch &f, const string &d) {
  for (unsigned char c : d)
    if (c < 0x20 || c == 0x7f) return "That folder name has unsupported characters.";
  if (d == "/") return "Choose a folder that holds your files, not the whole system.";
#ifdef _WIN32
  for (const char *s : {"/Windows", "/Program Files", "/Program Files (x86)", "/ProgramData", "/dev"})
#else
  for (const char *s : {"/proc", "/sys", "/dev", "/etc", "/run", "/boot", "/usr", "/bin", "/sbin", "/lib", "/var/lib"})
#endif
    if (within(d, s)) return "DAN does not search system folders.";
  for (const string *a : {&f.config_dir, &f.data_dir})
    if (within(d, canonical_path(*a))) return "DAN does not search its own settings or data.";
  return "";
}

void FileSearch::load(const string &config, const string &data) {
  std::error_code ec;
  config_dir = fs::absolute(config, ec).string();
  data_dir = fs::absolute(data, ec).string();
  dirs.clear();
  std::ifstream f(config_dir + "/search-folders");
  string d;
  while (std::getline(f, d))
    if (!d.empty() && d[0] == '/' && canonical_path(d) == d && refusal(*this, d).empty() &&
        std::find(dirs.begin(), dirs.end(), d) == dirs.end())
      dirs.push_back(d);
}

void FileSearch::save() const {
  string p = config_dir + "/search-folders";
  {
    std::ofstream f(p + ".tmp", std::ios::trunc);
    for (auto &d : dirs) f << d << "\n";
  }
  chmod((p + ".tmp").c_str(), 0600);
  std::rename((p + ".tmp").c_str(), p.c_str());
}

string FileSearch::add(const string &path) {
  string d = user_dir(path);
  std::error_code ec;
  if (d.empty() || !fs::is_directory(d, ec)) return "No such folder: " + path;
  string why = refusal(*this, d);
  if (!why.empty()) return why;
  if (std::find(dirs.begin(), dirs.end(), d) != dirs.end()) return d + " is already searched.";
  if (dirs.size() >= 20) return "You can search at most 20 folders.";
  dirs.push_back(d);
  save();
  return "";
}

bool FileSearch::remove(const string &which) {
  string w = trim(which);
  if (lower(w) == "all") {
    bool any = !dirs.empty();
    dirs.clear();
    save();
    return any;
  }
  size_t i = dirs.size();
  if (!w.empty() && w.size() <= 3 && w.find_first_not_of("0123456789") == string::npos) i = (size_t)std::atoi(w.c_str()) - 1;
  else {
    string d = user_dir(w);
    for (size_t k = 0; k < dirs.size(); k++)
      if (dirs[k] == d) i = k;
  }
  if (i >= dirs.size()) return false;
  dirs.erase(dirs.begin() + i);
  save();
  return true;
}

static bool one_of(const string &e, std::initializer_list<const char *> l) {
  for (auto x : l)
    if (e == x) return true;
  return false;
}

static string ext_of(const string &n) {
  size_t d = n.rfind('.');
  return d == string::npos ? "" : lower(n.substr(d + 1));
}

static std::vector<string> terms(const string &q) {
  static const std::set<string> stop = {"a", "an", "the", "of", "in", "on", "at", "to", "for", "and", "or", "is", "are",
                                         "was", "what", "where", "when", "who", "how", "did", "do", "does", "my", "i",
                                         "me", "about", "with", "from", "that", "this", "it", "be", "say", "says", "said"};
  std::vector<string> all, out;
  string w;
  auto flush = [&] {
    if (!w.empty()) all.push_back(w);
    w.clear();
  };
  for (unsigned char c : lower(q)) {
    if (std::isalnum(c) || c >= 0x80 || c == '_' || c == '-') w += (char)c;
    else flush();
  }
  flush();
  for (auto &t : all)
    if (!stop.count(t) && std::find(out.begin(), out.end(), t) == out.end()) out.push_back(t);
  return out.empty() ? all : out;
}

static size_t cp_floor(const string &s, size_t i) {
  while (i > 0 && i < s.size() && ((unsigned char)s[i] & 0xC0) == 0x80) i--;
  return i;
}

static string cut(const string &s, size_t at, size_t before, size_t len) {
  size_t a = cp_floor(s, at > before ? at - before : 0);
  size_t b = cp_floor(s, std::min(s.size(), a + len));
  string o = trim(s.substr(a, b - a));
  return (a ? "..." : "") + o + (b < s.size() ? "..." : "");
}

std::vector<FileHit> FileSearch::search(const string &query, int &scanned, const std::atomic<bool> *cancel) {
  scanned = 0;
  std::vector<FileHit> hits;
  auto words = terms(query);
  if (words.empty()) return hits;
  string phrase = lower(trim(query));
  string cfg = canonical_path(config_dir), data = canonical_path(data_dir);
  std::set<string> seen;
  size_t total = 0;
  for (auto &kv : cache_) total += kv.second.text.size();
  const size_t kMaxFile = 512 << 10, kMaxTotal = 64 << 20;

  for (const string &root : dirs) {
    if (canonical_path(root) != root) continue;  // replaced by a link since it was added
    std::error_code ec;
    fs::recursive_directory_iterator it(root, fs::directory_options::skip_permission_denied, ec), end;
    for (; !ec && it != end; it.increment(ec)) {
      if (cancel && *cancel) return {};
      if (scanned >= 5000) break;
      string name = it->path().filename().string(), lname = lower(name), p = it->path().string();
      struct stat st;
      if (lstat(p.c_str(), &st) != 0) continue;
      if (S_ISDIR(st.st_mode)) {
        if (name[0] == '.' || it.depth() >= 8 || within(p, cfg) || within(p, data) ||
            one_of(lname, {"node_modules", "venv", "__pycache__", "site-packages", "build", "target", "snap"}))
          it.disable_recursion_pending();
        continue;
      }
      if (!S_ISREG(st.st_mode) || name[0] == '.' || st.st_size == 0 || st.st_size > (20 << 20)) continue;
      if (!seen.insert(p).second) continue;
      string e = ext_of(name);
      bool plain = one_of(e, {"txt", "md", "markdown", "org", "rst", "csv", "tsv", "log", "json", "yaml", "yml", "toml", "tex",
                              "ini", "py", "c", "h", "cpp", "hpp", "js", "ts", "go", "rs", "java", "sh", "css", "xml"});
      bool doc = one_of(e, {"pdf", "docx", "odt", "pptx", "xlsx", "epub", "html", "htm"});
      if (!plain && !doc) continue;
      bool secret = false;
      for (const char *k : {"password", "passwd", "secret", "credential", "id_rsa", "private_key", "token"})
        secret |= lname.find(k) != string::npos;
      if (secret) continue;
      scanned++;
      int64_t mt = (int64_t)st.st_mtim.tv_sec * 1000000000 + st.st_mtim.tv_nsec;
      Entry &en = cache_[p];
      if (en.mtime != mt || en.size != st.st_size) {
        total -= en.text.size();
        en = Entry();
        en.mtime = mt, en.size = st.st_size;
        if (total < kMaxTotal) {
          if (plain) {
            std::ifstream f(p, std::ios::binary);
            en.text.resize((size_t)std::min<int64_t>(st.st_size, kMaxFile));
            f.read(en.text.data(), en.text.size());
            en.text.resize((size_t)f.gcount());
            if (en.text.find('\0') != string::npos) en.text.clear();
          } else {
            string err;
            en.text = read_document(p, err);
            if (en.text.size() > kMaxFile) en.text.resize(cp_floor(en.text, kMaxFile));
          }
          en.low = lower(en.text);
          total += en.text.size();
        }
      }
      if (en.text.empty() || en.low.size() != en.text.size()) continue;

      // Score windows of text by how many query words they hold.
      const size_t win = 900;
      int best = 0;
      size_t best_at = 0;
      int name_hits = 0;
      for (auto &w : words) name_hits += lname.find(w) != string::npos;
      for (size_t s = 0; s < en.low.size(); s += win / 2) {
        string part = en.low.substr(s, win);
        int found = 0, count = 0;
        size_t first = string::npos;
        for (auto &w : words) {
          size_t k = part.find(w);
          if (k == string::npos) continue;
          found++;
          first = std::min(first, k);
          for (int n = 0; k != string::npos && n < 5; n++, k = part.find(w, k + w.size())) count++;
        }
        if (!found) continue;
        int sc = found * 100 + count * 3 + (words.size() > 1 && part.find(phrase) != string::npos ? 80 : 0);
        if (sc > best) best = sc, best_at = s + first;
      }
      if (!best && !name_hits) continue;
      FileHit h;
      h.path = p;
      h.score = best + name_hits * 60;
      h.snippet = cut(en.text, best_at, 40, 140);
      for (char &c : h.snippet)
        if (c == '\n' || c == '\r' || c == '\t') c = ' ';
      h.passage = cut(en.text, best_at, 250, 900);
      hits.push_back(std::move(h));
    }
  }
  for (auto i = cache_.begin(); i != cache_.end();) i = seen.count(i->first) ? std::next(i) : cache_.erase(i);
  std::sort(hits.begin(), hits.end(), [](const FileHit &a, const FileHit &b) { return a.score != b.score ? a.score > b.score : a.path < b.path; });
  if (!hits.empty()) {
    int top = hits[0].score;
    hits.erase(std::remove_if(hits.begin(), hits.end(), [&](const FileHit &h) { return h.score < top / 2; }), hits.end());
  }
  if (hits.size() > 5) hits.resize(5);
  return hits;
}

string files_query(const string &text) {
  string t = trim(text), l = lower(t);
  if (t.size() > 300) return "";
  size_t skip = 0;
  for (const char *p : {"please ", "can you ", "could you ", "dan, "})
    if (l.compare(skip, string(p).size(), p) == 0) skip += string(p).size();
  for (const char *s : {"search my files for ", "search my notes for ", "search my documents for ", "search my folders for ",
                        "search my docs for ", "look in my files for ", "look in my notes for ", "look through my files for ",
                        "look through my notes for ", "find in my files ", "find in my notes ", "what do my notes say about ",
                        "what do my files say about ", "what do my documents say about ", "search files for ", "search notes for "}) {
    string k = s;
    if (l.compare(skip, k.size(), k) != 0) continue;
    string q = trim(t.substr(skip + k.size()));
    while (!q.empty() && string("?.!").find(q.back()) != string::npos) q.pop_back();
    return trim(q);
  }
  return "";
}

string pick_folder() {
  string z = find_program("zenity"), out;
  if (z.empty()) return "";
  const char *home = getenv("HOME");
  if (capture({z, "--file-selection", "--directory", "--title=Choose a folder to search",
               string("--filename=") + (home ? home : "/") + "/"}, out) != 0)
    return "";
  out = trim(out);
  size_t nl = out.find_last_of('\n');
  return nl == string::npos ? out : out.substr(nl + 1);
}
