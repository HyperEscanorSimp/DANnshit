#include "models.h"
#include "json.h"
#include "store.h"

#include <algorithm>
#include <cctype>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <fcntl.h>
#include <filesystem>
#include <fstream>
#include <initializer_list>
#include <signal.h>
#include <sys/prctl.h>
#include <sys/stat.h>
#include <sys/wait.h>
#include <unistd.h>

namespace fs = std::filesystem;

const std::vector<CatalogModel> kCatalog = {
    {"LFM3 1.7B", "1.1 GB", "https://huggingface.co/LiquidAI/LFM3-1.7B-GGUF/resolve/main/LFM3-1.7B-Q4_K_M.gguf"},
    {"Qwen3.5 0.8B", "0.5 GB",
     "https://huggingface.co/unsloth/Qwen3.5-0.8B-GGUF/resolve/main/Qwen3.5-0.8B-Q4_K_M.gguf"},
    {"Qwen3.5 2B", "1.3 GB", "https://huggingface.co/unsloth/Qwen3.5-2B-GGUF/resolve/main/Qwen3.5-2B-Q4_K_M.gguf"},
    {"Qwen3 1.7B", "1.1 GB", "https://huggingface.co/unsloth/Qwen3-1.7B-GGUF/resolve/main/Qwen3-1.7B-Q4_K_M.gguf"},
    {"Qwen2.5 1.5B Instruct", "1.1 GB",
     "https://huggingface.co/Qwen/Qwen2.5-1.5B-Instruct-GGUF/resolve/main/qwen2.5-1.5b-instruct-q4_k_m.gguf"},
    {"Gemma 3 1B", "0.8 GB",
     "https://huggingface.co/unsloth/gemma-3-1b-it-GGUF/resolve/main/gemma-3-1b-it-Q4_K_M.gguf"},
};

std::string models_dir(const std::string &data_dir) {
  std::string d = data_dir + "/models";
  std::error_code ec;
  fs::create_directories(d, ec);
  return d;
}

std::string real_path(const std::string &p) {
  char *r = realpath(p.c_str(), nullptr);
  if (!r) return p;
  std::string s = r;
  free(r);
  return s;
}

std::string base_name(const std::string &p) { return fs::path(p).filename().string(); }

std::string human_size(double n) {
  char buf[32];
  if (n >= 1e9) std::snprintf(buf, sizeof buf, "%.1f GB", n / 1e9);
  else std::snprintf(buf, sizeof buf, "%.0f MB", n / 1e6);
  return buf;
}

std::string file_size(const std::string &p) {
  std::error_code ec;
  auto n = fs::file_size(p, ec);
  return ec ? "?" : human_size((double)n);
}

bool is_gguf(const std::string &p) {
  std::ifstream f(p, std::ios::binary);
  char m[4] = {0};
  return f.read(m, 4) && std::string(m, 4) == "GGUF";
}

std::vector<std::string> list_models(const std::string &data_dir) {
  char exe[4096] = {0};
  ssize_t n = readlink("/proc/self/exe", exe, sizeof exe - 1);
  std::string dir = n > 0 ? fs::path(std::string(exe, n)).parent_path().string() : ".";
  std::vector<std::string> out;
  for (const std::string &d : {data_dir + "/models", std::string("models"), dir + "/../models", dir + "/models"}) {
    std::error_code ec;
    std::vector<std::string> found;
    for (fs::directory_iterator it(d, ec), end; !ec && it != end; it.increment(ec)) {
      std::string p = it->path().string();
      if (lower(it->path().extension().string()) == ".gguf" && file_exists(p) &&
          lower(it->path().filename().string()).find("mmproj") == std::string::npos)
        found.push_back(real_path(p));
    }
    std::sort(found.begin(), found.end());
    for (auto &f : found)
      if (std::find(out.begin(), out.end(), f) == out.end()) out.push_back(f);
  }
  return out;
}

std::string url_model_name(const std::string &url) {
  if (lower(url.substr(0, 8)) != "https://" || url.size() < 12) return "";
  for (unsigned char c : url)
    if (c <= 32 || c == 127) return "";
  std::string path = url.substr(8, url.find_first_of("?#") - 8);
  size_t slash = path.find_last_of('/');
  if (slash == std::string::npos || slash == 0) return "";
  std::string name = path.substr(slash + 1), clean;
  for (unsigned char c : name) clean += (std::isalnum(c) || c == '.' || c == '-' || c == '_') ? (char)c : '_';
  if (clean.size() <= 5 || lower(clean.substr(clean.size() - 5)) != ".gguf" || clean[0] == '.') return "";
  return clean;
}

namespace {

std::string find_exe(const char *name) {
  const char *env = std::getenv("PATH");
  std::string path = env ? env : "/usr/bin:/bin";
  for (size_t b = 0; b <= path.size();) {
    size_t e = path.find(':', b);
    if (e == std::string::npos) e = path.size();
    std::string p = path.substr(b, e - b) + "/" + name;
    if (e > b && access(p.c_str(), X_OK) == 0) return p;
    b = e + 1;
  }
  return "";
}

// Runs a program and captures its output.
int run(const std::vector<std::string> &args, std::string &out, std::atomic<int> *pid_out = nullptr,
        const std::function<void(const std::string &)> *seen = nullptr) {
  int fd[2];
  if (pipe2(fd, O_CLOEXEC) != 0) return -1;
  std::vector<char *> argv;
  for (auto &a : args) argv.push_back(const_cast<char *>(a.c_str()));
  argv.push_back(nullptr);
#ifdef _WIN32
  pid_t pid = dan_spawn(argv.data(), nullptr, fd[1]);
#else
  pid_t pid = fork();
#endif
  if (pid < 0) {
    close(fd[0]);
    close(fd[1]);
    return -1;
  }
  if (pid == 0) {
    prctl(PR_SET_PDEATHSIG, SIGTERM);
    prctl(PR_SET_NO_NEW_PRIVS, 1, 0, 0, 0);
    int null = open("/dev/null", O_RDONLY);
    dup2(null, 0);
    dup2(fd[1], 1);
    dup2(fd[1], 2);
    execv(argv[0], argv.data());
    _exit(127);
  }
  if (pid_out) *pid_out = pid;
  close(fd[1]);
  char buf[1024];
  ssize_t n;
  while ((n = read(fd[0], buf, sizeof buf)) > 0) {
    if (out.size() < (8u << 20)) out.append(buf, n);
    if (seen) (*seen)(std::string(buf, n));
  }
  close(fd[0]);
  int st = 0;
  waitpid(pid, &st, 0);
  if (pid_out) *pid_out = 0;
  return WIFEXITED(st) ? WEXITSTATUS(st) : -1;
}

}  // namespace

std::string find_program(const char *name) { return find_exe(name); }
int capture(const std::vector<std::string> &args, std::string &out, std::atomic<int> *pid) { return run(args, out, pid); }
int capture_live(const std::vector<std::string> &args, std::string &out, std::atomic<int> *pid,
                 const std::function<void(const std::string &)> &seen) { return run(args, out, pid, &seen); }

std::string hf_repo_id(const std::string &in) {
  std::string s = trim(in);
  for (const char *p : {"https://huggingface.co/", "http://huggingface.co/", "huggingface.co/", "hf.co/"})
    if (lower(s).rfind(p, 0) == 0) {
      s = s.substr(std::string(p).size());
      break;
    }
  size_t a = s.find('/');
  if (a == std::string::npos) return "";
  size_t b = s.find('/', a + 1);
  std::string owner = s.substr(0, a), name = s.substr(a + 1, b == std::string::npos ? std::string::npos : b - a - 1);
  for (const std::string *part : {&owner, &name}) {
    if (part->empty() || (*part)[0] == '.') return "";
    for (unsigned char c : *part)
      if (!std::isalnum(c) && c != '-' && c != '_' && c != '.') return "";
  }
  return owner + "/" + name;
}

std::vector<RepoFile> hf_list(const std::string &repo, std::string &error) {
  std::vector<RepoFile> files;
  std::string curl = find_exe("curl"), out;
  if (curl.empty()) {
    error = "curl is not installed.";
    return files;
  }
  std::string url = "https://huggingface.co/api/models/" + repo + "/tree/main?recursive=true";
  if (run({curl, "-q", "-fsSL", "--proto", "=https", "--proto-redir", "=https", "--max-time", "30", "--", url}, out)) {
    error = "Could not list " + repo + ": " + trim(out);
    return files;
  }
  try {
    common_json j = common_json::parse(out);
    for (size_t i = 0; i < j.size(); i++) {
      const common_json &f = j[i];
      std::string path = f.value("path", "");
      if (f.value("type", "") != "file" || lower(fs::path(path).extension().string()) != ".gguf") continue;
      files.push_back({path, f.contains("size") ? f.at("size").get<int64_t>() : 0});
    }
  } catch (const std::exception &) {
    error = "Unexpected response from Hugging Face.";
    return {};
  }
  if (files.empty()) error = repo + " has no .gguf files.";
  return files;
}

std::string hf_file_url(const std::string &repo, const std::string &path) {
  std::string enc;
  for (unsigned char c : path) {
    if (std::isalnum(c) || std::strchr("-._~/", c)) enc += (char)c;
    else {
      char b[4];
      std::snprintf(b, sizeof b, "%%%02X", c);
      enc += b;
    }
  }
  return "https://huggingface.co/" + repo + "/resolve/main/" + enc;
}

bool has_file_picker() { return !find_exe("zenity").empty(); }

std::string pick_model_file() {
  std::string z = find_exe("zenity"), out;
  if (z.empty()) return "";
  const char *home = std::getenv("HOME");
  int rc = run({z, "--file-selection", "--title=Choose a GGUF model", "--file-filter=GGUF models | *.gguf *.GGUF",
                std::string("--filename=") + (home ? home : "/") + "/"},
               out);
  if (rc != 0) return "";
  out = trim(out);
  size_t nl = out.find_last_of('\n');
  return nl == std::string::npos ? out : out.substr(nl + 1);
}

Download::~Download() {
  cancel();
  if (thread_.joinable()) thread_.join();
}

void Download::start(const std::string &url, const std::string &dest) {
  dest_ = dest;
  error_.clear();
  total_ = 0;
  cancelled_ = false;
  done_ = false;
  active_ = true;
  thread_ = std::thread([this, url] {
    run(url);
    done_ = true;
  });
}

void Download::cancel() {
  if (!active_) return;
  cancelled_ = true;
  int p = pid_;
  if (p > 0) kill(p, SIGTERM);
}

void Download::run(std::string url) {
  std::string curl = find_exe("curl");
  if (curl.empty()) {
    error_ = "curl is not installed.";
    return;
  }
  std::vector<std::string> common = {curl, "-q", "-fL", "--proto", "=https", "--proto-redir", "=https",
                                     "--connect-timeout", "20"};
  std::string headers;
  std::vector<std::string> head = common;
  head.insert(head.end(), {"-sI", "--max-time", "30", "--", url});
  if (::run(head, headers, &pid_) == 0) {
    std::string h = lower(headers);
    size_t k = h.rfind("content-length:");
    if (k != std::string::npos) total_ = std::atoll(h.c_str() + k + 15);
  }
  if (cancelled_) {
    error_ = "Download cancelled.";
    return;
  }
  std::string part = dest_ + ".part", out;
  std::vector<std::string> get = common;
  get.insert(get.end(), {"-sS", "--retry", "3", "-C", "-", "-o", part, "--", url});
  int rc = ::run(get, out, &pid_);
  if (cancelled_) {
    error_ = "Download cancelled. Starting it again resumes where it stopped.";
    return;
  }
  if (rc != 0) {
    error_ = "Download failed: " + (trim(out).empty() ? "curl exit " + std::to_string(rc) : trim(out));
    return;
  }
  std::string ext = lower(fs::path(dest_).extension().string());
  bool other = ext == ".zip" || ext == ".safetensors" || ext == ".tgz";
  if (!other && !is_gguf(part)) {
    std::remove(part.c_str());
    error_ = "The downloaded file is not a GGUF model.";
    return;
  }
  if (std::rename(part.c_str(), dest_.c_str()) != 0) error_ = "Could not save " + dest_;
}

std::string Download::finish(std::string &error) {
  if (thread_.joinable()) thread_.join();
  active_ = false;
  done_ = false;
  error = error_;
  return error_.empty() ? dest_ : "";
}

std::string Download::progress() const {
  struct stat st;
  double got = stat((dest_ + ".part").c_str(), &st) == 0 ? (double)st.st_size : 0;
  double total = (double)total_;
  char buf[160];
  if (total > 0)
    std::snprintf(buf, sizeof buf, "downloading %s  %d%%  (%.0f / %.0f MB)  Esc cancels", base_name(dest_).c_str(),
                  (int)std::min(100.0, got * 100 / total), got / 1e6, total / 1e6);
  else
    std::snprintf(buf, sizeof buf, "downloading %s  %.0f MB  Esc cancels", base_name(dest_).c_str(), got / 1e6);
  return buf;
}

namespace {

std::vector<std::string> name_words(const std::string &text) {
  std::vector<std::string> out;
  std::string w;
  for (unsigned char c : lower(text)) {
    if (std::isalnum(c) || c >= 0x80 || (c == '.' && !w.empty() && std::isdigit((unsigned char)w.back()))) {
      w += (char)c;
    } else if (!w.empty()) {
      if (w.back() == '.') w.pop_back();
      out.push_back(w);
      w.clear();
    }
  }
  if (!w.empty()) {
    if (w.back() == '.') w.pop_back();
    out.push_back(w);
  }
  return out;
}

std::string compact(const std::string &text) {
  std::string o;
  for (unsigned char c : lower(text))
    if (std::isalnum(c) || c >= 0x80) o += (char)c;
  return o;
}

std::string stem_of(const std::string &path) {
  std::string n = lower(base_name(path));
  if (n.size() > 5 && n.compare(n.size() - 5, 5, ".gguf") == 0) n.resize(n.size() - 5);
  return n;
}

}  // namespace

int find_model(const std::vector<std::string> &models, const std::string &query, std::string &error) {
  std::string q = lower(trim(query));
  while (!q.empty() && (q.back() == '.' || q.back() == '"' || q.back() == '`')) q.pop_back();
  while (!q.empty() && (q[0] == '"' || q[0] == '`' || q[0] == '#')) q.erase(0, 1);
  if (q.rfind("model ", 0) == 0) q = trim(q.substr(6));
#ifdef _WIN32
  q = lower(dan_user_path(q));
#endif
  if (q.empty()) {
    error = "Say which installed model to switch to.";
    return -1;
  }
  if (q.size() <= 3 && q.find_first_not_of("0123456789") == std::string::npos) {
    int i = std::atoi(q.c_str()) - 1;
    if (i >= 0 && i < (int)models.size()) return i;
    error = "There is no installed model " + q + ".";
    return -1;
  }
  if (q.find('/') != std::string::npos) {
    for (size_t i = 0; i < models.size(); i++)
      if (lower(models[i]) == q) return (int)i;
    error = "Only installed models can be switched to from chat.";
    return -1;
  }
  std::string want = stem_of(q);
  for (size_t i = 0; i < models.size(); i++)
    if (stem_of(models[i]) == want) return (int)i;

  std::vector<std::string> words;
  for (auto &w : name_words(want))
    if (w != "the" && w != "model" && w != "gguf" && w != "a" && w != "to") words.push_back(compact(w));
  std::vector<int> hits;
  if (!words.empty())
    for (size_t i = 0; i < models.size(); i++) {
      std::string n = compact(stem_of(models[i]));
      bool all = true;
      for (auto &w : words)
        if (n.find(w) == std::string::npos) all = false;
      if (all) hits.push_back((int)i);
    }
  if (hits.size() == 1) return hits[0];
  if (hits.empty()) {
    error = "No installed model matches \"" + trim(query) + "\".";
  } else {
    error = "Several installed models match \"" + trim(query) + "\":";
    for (int i : hits) error += " " + std::to_string(i + 1) + ". " + base_name(models[i]);
  }
  return -1;
}

int mentioned_model(const std::vector<std::string> &models, const std::string &text, const std::string &current) {
  auto words = name_words(text);
  int best = -1, top = 0;
  bool tie = false;
  for (size_t i = 0; i < models.size(); i++) {
    if (models[i] == current) continue;
    auto parts = name_words(stem_of(models[i]));
    if (parts.empty()) continue;
    std::string fam;
    for (unsigned char c : parts[0]) {
      if (!std::isalpha(c)) break;
      fam += (char)c;
    }
    int score = 0;
    for (auto &w : words) {
      if (w == parts[0]) score += 4;
      else if (fam.size() >= 3 && w.rfind(fam, 0) == 0) score += 2;
    }
    if (!score) continue;
    for (size_t k = 1; k < parts.size() && k < 3; k++)
      if (std::find(words.begin(), words.end(), parts[k]) != words.end()) score++;
    if (score > top) best = (int)i, top = score, tie = false;
    else if (score == top) tie = true;
  }
  return tie ? -1 : best;
}

bool names_missing_model(const std::vector<std::string> &models, const std::string &text) {
  auto words = name_words(text);
  size_t k = words.size();
  for (size_t i = 0; i < words.size(); i++)
    if (words[i] == "to" || words[i] == "use" || words[i] == "load") k = i + 1;
  while (k < words.size() && (words[k] == "the" || words[k] == "a" || words[k] == "my")) k++;
  if (k >= words.size()) return false;
  const std::string &w = words[k];
  for (const char *g : {"model", "models", "other", "another", "different", "new", "next", "previous", "last", "old",
                        "smaller", "smallest", "bigger", "larger", "largest", "faster", "fastest", "slower", "better",
                        "best", "smarter", "default", "one", "it", "that", "this", "number", "first", "second",
                        "third", "llm", "something", "any", "me", "you", "your", "be", "do", "switch", "change"})
    if (w == g) return false;
  if (w.find_first_not_of("0123456789") == std::string::npos) return false;
  std::string c = compact(w);
  for (auto &m : models)
    if (compact(stem_of(m)).find(c) != std::string::npos) return false;
  return true;
}

bool asks_model_switch(const std::string &text, const std::vector<std::string> &models) {
  auto words = name_words(text);
  auto has = [&](std::initializer_list<const char *> list) {
    for (auto &w : words)
      for (const char *x : list)
        if (w == x) return true;
    return false;
  };
  if (!has({"switch", "switching", "change", "swap", "use", "load", "try", "go", "move", "select", "choose", "pick",
            "activate", "run", "set", "back"}))
    return false;
  // Asking which command does it is a question about the app.
  if (has({"command", "commands"}) && has({"which", "what", "how"})) return false;
  if (has({"model", "models", "llm"})) return true;
  if (!has({"switch", "switching", "swap", "load", "use", "back"})) return false;
  // "switch to Qwen" names a model family without saying "model".
  for (auto &m : models) {
    std::string fam;
    for (unsigned char c : stem_of(m)) {
      if (!std::isalpha(c)) break;
      fam += (char)c;
    }
    if (fam.size() < 3) continue;
    for (auto &w : words)
      if (w.rfind(fam, 0) == 0) return true;
  }
  return false;
}
