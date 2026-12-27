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
      if (lower(it->path().extension().string()) == ".gguf" && file_exists(p)) found.push_back(real_path(p));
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
int run(const std::vector<std::string> &args, std::string &out, std::atomic<int> *pid_out = nullptr) {
  int fd[2];
  if (pipe2(fd, O_CLOEXEC) != 0) return -1;
  std::vector<char *> argv;
  for (auto &a : args) argv.push_back(const_cast<char *>(a.c_str()));
  argv.push_back(nullptr);
  pid_t pid = fork();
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
  while ((n = read(fd[0], buf, sizeof buf)) > 0)
    if (out.size() < (8u << 20)) out.append(buf, n);
  close(fd[0]);
  int st = 0;
  waitpid(pid, &st, 0);
  if (pid_out) *pid_out = 0;
  return WIFEXITED(st) ? WEXITSTATUS(st) : -1;
}

}  // namespace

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
  if (!is_gguf(part)) {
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
