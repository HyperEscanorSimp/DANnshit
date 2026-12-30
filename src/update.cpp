#include "update.h"
#include "prebuilt.h"
#include "remote.h"
#include "specs.h"
#include "store.h"

#include <algorithm>
#include <cerrno>
#include <chrono>
#include <csignal>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <ctime>
#include <fcntl.h>
#include <filesystem>
#include <fstream>
#include <functional>
#include <poll.h>
#include <sstream>
#include <sys/prctl.h>
#ifndef _WIN32
#include <sys/resource.h>
#endif
#include <sys/stat.h>
#include <sys/wait.h>
#include <unistd.h>
#include <unordered_map>

namespace fs = std::filesystem;
using std::string;

string self_exe() {
  char buf[4096] = {0};
  ssize_t n = readlink("/proc/self/exe", buf, sizeof buf - 1);
  return n > 0 ? string(buf, n) : "";
}

static bool safe_ref(const string &s) {
  if (s.empty() || s[0] == '-' || s[0] == '/' || s.find("..") != string::npos) return false;
  for (unsigned char c : s)
    if (c <= ' ' || c == 127 || c == ':' || c == '~' || c == '^' || c == '?' || c == '*' || c == '[' || c == '\\')
      return false;
  return true;
}

static bool is_sha(const string &s) {
  return (s.size() == 40 || s.size() == 64) && s.find_first_not_of("0123456789abcdef") == string::npos;
}

static string tail_of(const string &s, size_t n) {
  string t = trim(s);
  return t.size() > n ? "..." + t.substr(t.size() - n) : t;
}

static bool copy_binary(const string &from, const string &to) {
  std::error_code ec;
  string tmp = to + ".new";
  fs::remove(tmp, ec);
  if (!fs::copy_file(from, tmp, fs::copy_options::overwrite_existing, ec) || ec) {
    fs::remove(tmp, ec);
    return false;
  }
  chmod(tmp.c_str(), 0755);
  if (std::rename(tmp.c_str(), to.c_str()) != 0) {
    fs::remove(tmp, ec);
    return false;
  }
  return true;
}

// Runs a program in `dir` and captures its output. A negative result means it was stopped or failed to start.
// `on_out` sees the output as it arrives. A build runs at low priority so replies stay fast.
static int spawn(const std::vector<string> &args, const string &dir, string &out, int timeout,
                 std::atomic<bool> *cancel, std::ofstream *log,
                 const std::function<void(const char *, size_t)> &on_out = nullptr) {
  int fd[2];
  if (pipe2(fd, O_CLOEXEC) != 0) return -1;
  std::vector<char *> argv;
  for (auto &a : args) argv.push_back(const_cast<char *>(a.c_str()));
  argv.push_back(nullptr);
#ifdef _WIN32
  pid_t pid = dan_spawn(argv.data(), dir.c_str(), fd[1], DAN_QUIET_GIT);
#else
  pid_t pid = fork();
#endif
  if (pid < 0) {
    close(fd[0]);
    close(fd[1]);
    return -1;
  }
  if (pid == 0) {
    setpgid(0, 0);
    prctl(PR_SET_PDEATHSIG, SIGTERM);
#ifndef _WIN32
    if (on_out) setpriority(PRIO_PROCESS, 0, 10);
#endif
    if (prctl(PR_SET_NO_NEW_PRIVS, 1, 0, 0, 0) != 0 || chdir(dir.c_str()) != 0) _exit(127);
    int null = open("/dev/null", O_RDONLY);
    dup2(null, 0);
    dup2(fd[1], 1);
    dup2(fd[1], 2);
    for (int i = 3; i < 1024; i++) close(i);
    setenv("GIT_TERMINAL_PROMPT", "0", 1);
    setenv("GCM_INTERACTIVE", "never", 1);
    setenv("GIT_SSH_COMMAND", "ssh -o BatchMode=yes", 0);
    setenv("LC_ALL", "C", 1);
    execvp(argv[0], argv.data());
    _exit(127);
  }
  setpgid(pid, pid);
  close(fd[1]);
  auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(timeout);
  bool stopped = false;
  char buf[4096];
  for (;;) {
    if ((cancel && *cancel) || std::chrono::steady_clock::now() > deadline) {
      kill(-pid, SIGKILL);
      stopped = true;
      break;
    }
    pollfd p{fd[0], POLLIN, 0};
    int r = ::poll(&p, 1, 200);
    if (r <= 0) continue;
    ssize_t n = read(fd[0], buf, sizeof buf);
    if (n < 0 && errno == EINTR) continue;
    if (n <= 0) break;
    if (log) log->write(buf, n).flush();
    if (on_out) on_out(buf, n);
    out.append(buf, n);
    if (out.size() > (1u << 20)) out.erase(0, out.size() - (1u << 19));
  }
  close(fd[0]);
  int st = 0;
  while (waitpid(pid, &st, 0) < 0 && errno == EINTR) {}
  if (stopped) return -1;
  return WIFEXITED(st) ? WEXITSTATUS(st) : -1;
}

static string git_out(const string &repo, std::vector<string> args) {
  args.insert(args.begin(), "git");
  string out;
  return spawn(args, repo, out, 10, nullptr, nullptr) == 0 ? trim(out) : "";
}

Install load_install(const string &data_dir, const string &exe) {
  Install in;
  std::ifstream f(data_dir + "/install");
  string line;
  while (std::getline(f, line)) {
    size_t eq = line.find('=');
    if (eq == string::npos) continue;
    string k = line.substr(0, eq), v = trim(line.substr(eq + 1));
    if (k == "repo") in.repo = v;
    else if (k == "branch") in.branch = v;
    else if (k == "remote") in.remote = v;
    else if (k == "upstream") in.upstream = v;
    else if (k == "commit") in.commit = v;
    else if (k == "previous") in.previous = v;
  }
  if (in.repo.empty() && !exe.empty()) {
    fs::path build = fs::path(exe).parent_path();
    fs::path repo = build.parent_path();
    std::error_code ec;
    if (build.filename() == "build" && fs::exists(repo / ".git", ec) && fs::exists(repo / "setup.sh", ec)) {
      in.repo = repo.string();
      in.branch = git_out(in.repo, {"symbolic-ref", "--quiet", "--short", "HEAD"});
      in.remote = git_out(in.repo, {"config", "--get", "branch." + in.branch + ".remote"});
      string merge = git_out(in.repo, {"config", "--get", "branch." + in.branch + ".merge"});
      if (merge.rfind("refs/heads/", 0) == 0) in.upstream = merge.substr(11);
      in.commit = git_out(in.repo, {"rev-parse", "HEAD"});
    }
  }
  if (in.remote.empty() || in.remote == ".") in.remote = "origin";
  if (in.upstream.empty()) in.upstream = in.branch;
  if (in.repo.empty() || in.repo[0] != '/' || !safe_ref(in.branch) || !safe_ref(in.remote) ||
      !safe_ref(in.upstream) || !is_sha(in.commit))
    return Install();
  if (!is_sha(in.previous)) in.previous.clear();
  return in;
}

void save_install(const string &data_dir, const Install &in) {
  string p = data_dir + "/install";
  {
    std::ofstream f(p + ".tmp", std::ios::trunc);
    f << "repo=" << in.repo << "\nbranch=" << in.branch << "\nremote=" << in.remote << "\nupstream=" << in.upstream
      << "\ncommit=" << in.commit << "\nprevious=" << in.previous << "\n";
  }
  std::rename((p + ".tmp").c_str(), p.c_str());
}

// "matrixchat" for "Matrix Chat", "matrix-chat" and the like.
static string squash(const string &s) {
  string o;
  for (char c : lower(s))
    if (c != ' ' && c != '-' && c != '_') o += c;
  return o;
}

string shown_branch(const string &branch) { return squash(branch).find("matrixchat") == string::npos ? branch : ""; }

static bool rename_entry(const string &desktop, bool known) {
  struct stat st;
  if (lstat(desktop.c_str(), &st) != 0 || !S_ISREG(st.st_mode) || st.st_size > 65536) return false;
  std::ifstream f(desktop);
  std::stringstream ss;
  ss << f.rdbuf();
  string in = ss.str(), s, line;
  bool entry = false, found = false, wm = false, ours = known, changed = false;
  size_t end = string::npos;  // where the [Desktop Entry] group ends
  for (size_t at = 0; at < in.size();) {
    size_t nl = in.find('\n', at);
    nl = nl == string::npos ? in.size() : nl + 1;
    line = in.substr(at, nl - at);
    at = nl;
    string t = trim(line);
    size_t eq = t.find('=');
    if (!t.empty() && t[0] == '[') {
      if (entry) end = s.size();
      entry = t == "[Desktop Entry]";
      found |= entry;
    } else if (entry && eq != string::npos) {
      string k = trim(t.substr(0, eq)), v = trim(t.substr(eq + 1)), n = squash(v);
      if ((k == "Name" || k.rfind("Name[", 0) == 0) && n == "matrixchat") {
        line = k + "=DAN\n", changed = true;
      } else if (k == "StartupWMClass") {
        wm = true;
        if (n == "matrixchat") line = "StartupWMClass=DAN\n", changed = true;
      } else if (k == "Exec") {
        string cmd = !v.empty() && v[0] == '"' ? v.substr(1, v.find('"', 1) - 1) : v.substr(0, v.find(' '));
        if (fs::path(cmd).filename() == "matrixchat") ours = true;
      }
    }
    s += line;
  }
  if (!found || !ours) return false;
  if (!wm) {
    if (end == string::npos) end = s.size();
    s.insert(end, s[end - 1] == '\n' ? "StartupWMClass=DAN\n" : "\nStartupWMClass=DAN\n");
    changed = true;
  }
  if (!changed) return false;
  string tmp = desktop + ".tmp";
  unlink(tmp.c_str());
  int fd = open(tmp.c_str(), O_WRONLY | O_CREAT | O_EXCL | O_CLOEXEC | O_NOFOLLOW, st.st_mode & 0777);
  if (fd < 0) return false;
  chmod(tmp.c_str(), st.st_mode & 0777);  // desktop launchers must stay executable
  bool ok = write(fd, s.data(), s.size()) == (ssize_t)s.size();
  close(fd);
  if (ok && std::rename(tmp.c_str(), desktop.c_str()) == 0) {
    string dir = fs::path(desktop).parent_path().string(), out;
    if (fs::path(dir).filename() == "applications") spawn({"update-desktop-database", dir}, dir, out, 5, nullptr, nullptr);
    return true;
  }
  unlink(tmp.c_str());
  return false;
}

bool rename_menu_entry(const string &desktop) { return rename_entry(desktop, true); }

void fix_menu_entries() {
#ifndef _WIN32
  const char *h = std::getenv("HOME");
  if (!h || !*h) return;
  string home = h;
  auto xdg = [&](const char *k, const char *def) {
    const char *v = std::getenv(k);
    return v && *v == '/' ? string(v) : home + def;
  };
  string config = xdg("XDG_CONFIG_HOME", "/.config"), desk = home + "/Desktop";
  std::ifstream dirs(config + "/user-dirs.dirs");
  string line;
  const string key = "XDG_DESKTOP_DIR=\"";
  while (std::getline(dirs, line)) {
    line = trim(line);
    if (line.rfind(key, 0) != 0 || line.size() <= key.size() || line.back() != '"') continue;
    string d = line.substr(key.size(), line.size() - key.size() - 1);
    if (d.rfind("$HOME/", 0) == 0) d = home + d.substr(5);
    if (!d.empty() && d[0] == '/') desk = d;
  }
  rename_entry(home + "/.local/share/applications/matrixchat.desktop", true);
  for (const string &dir : {home + "/.local/share/applications", xdg("XDG_DATA_HOME", "/.local/share") + "/applications",
                            config + "/autostart", desk}) {
    std::error_code ec;
    for (fs::directory_iterator it(dir, ec), stop; !ec && it != stop; it.increment(ec))
      if (it->path().extension() == ".desktop") rename_entry(it->path().string(), false);
  }
#endif
}

Updater::~Updater() {
  cancel_ = true;
  if (thread_.joinable()) thread_.join();
}

void Updater::init(const string &data_dir, const string &exe) {
  data_dir_ = data_dir;
  exe_ = exe;
  log_ = data_dir + "/update.log";
  in_ = load_install(data_dir, exe);
}

int Updater::run(const std::vector<string> &args, string &out, int timeout, bool log) {
  out.clear();
  if (!log) return spawn(args, in_.repo, out, timeout, &cancel_, nullptr);
  std::ofstream f(log_, std::ios::app);
  for (auto &a : args) f << a << ' ';
  f << '\n';
  return spawn(args, in_.repo, out, timeout, &cancel_, &f, [this](const char *p, size_t n) { on_build(p, n, false); });
}

void BuildProgress::clear() {
  *this = BuildProgress();
}

// Rough compile time of a source file, in average files.
static double file_cost(const string &name) {
  static const std::unordered_map<string, double> slow = {
      {"ggml-vulkan.cpp", 21}, {"main.cpp", 8}, {"unicode-data.cpp", 4}, {"ops.cpp", 4}, {"llama-model.cpp", 4}, {"llama-quant.cpp", 3}};
  auto it = slow.find(name);
  return it == slow.end() ? 1 : it->second;
}

void BuildProgress::feed(const char *p, size_t n, bool dry) {
  for (size_t i = 0; i < n; i++) {
    if (p[i] == '\n') read_line(dry), line.clear();
    else if (line.size() < 4096) line += p[i];
  }
}

void BuildProgress::read_line(bool dry) {
  size_t at = line.find("Building C");
  if (at == string::npos) {
    if (!dry && line.find("Linking CXX executable matrixchat") != string::npos) linking = true;
    return;
  }
  string name = line.substr(line.find_last_of("/ ") + 1);
  name = name.substr(0, name.find(".o"));
  double cost = file_cost(name);
  if (dry) {
    total++, total_cost += cost;
    return;
  }
  // The shader compiler is a nested build whose files are unknown until it is configured.
  if (line.find(" sc/") != string::npos && !shaders) {
    shaders = true;
    const int files = 255;
    if (total < started + files) total += files, total_cost += files;
  }
  int done = 0, all = 0;
  if (std::sscanf(line.c_str(), "[%d/%d]", &done, &all) == 2 && all > total) total_cost += all - total, total = all;
  started++, started_cost += cost;
  total = std::max(total, started), total_cost = std::max(total_cost, started_cost);
  running.push_back(cost);
  if ((int)running.size() > jobs) running.pop_front();
}

string BuildProgress::text(int secs) const {
  auto clock = [&] {
    char b[32];
    std::snprintf(b, sizeof b, "%d:%02d", secs / 60, secs % 60);
    return string(b);
  };
  if (linking) return "finishing, " + clock();
  if (!started) return clock();
  double done = started_cost;
  for (double c : running) done -= c / 2;
  double part = std::min(0.99, done / total_cost);
  string s = "file " + std::to_string(started) + " of " + std::to_string(total);
  if (total >= 10) s = std::to_string((int)(part * 100)) + "%, " + s;
  if (secs < 30 || part < 0.15 || total < 20) return s + ", " + clock();
  // The link and the largest files come late, so allow a little extra.
  double left = 1.25 * secs * (1 - part) / part;
  return s + (left < 60 ? ", under a minute left" : ", about " + std::to_string((int)(left / 60 + 0.5)) + " min left");
}

int Updater::git(std::initializer_list<string> args, string &out, int timeout) {
  std::vector<string> v{"git"};
  v.insert(v.end(), args.begin(), args.end());
  int r = run(v, out, timeout);
  out = trim(out);
  return r;
}

void Updater::stage(const string &s) {
  std::lock_guard<std::mutex> l(mu_);
  stage_ = s;
  building_ = false;
}

void Updater::on_build(const char *p, size_t n, bool dry) {
  std::lock_guard<std::mutex> l(mu_);
  progress_.feed(p, n, dry);
}

// Every core at low priority, but no more compilers than fit in free memory.
static int build_jobs(const string &data_dir) {
  int cores = std::max(1, (int)std::thread::hardware_concurrency());
#ifdef _WIN32
  (void)data_dir;
  return std::max(1, cores - 1);
#else
  long long room = read_specs(data_dir).ram_free / (450LL << 20);
  return (int)std::max(1LL, std::min<long long>(cores, room));
#endif
}

bool Updater::build(const std::vector<string> &conf) {
  string out;
  if (run(conf, out, 600, true) != 0) return false;
  int jobs = build_jobs(data_dir_);
  {
    std::lock_guard<std::mutex> l(mu_);
    progress_.clear();
    progress_.jobs = jobs;
  }
  std::vector<string> args = {"cmake", "--build", "build", "--target", "matrixchat"};
#ifndef _WIN32
  // Count the files first. CMake only merges header dependencies when a build starts, so do that before counting.
  const string app = "CMakeFiles/matrixchat.dir/";
  spawn({"make", "-C", "build", "-f", app + "build.make", app + "depend"}, in_.repo, out, 60, &cancel_, nullptr);
  auto dry = args;
  dry.insert(dry.end(), {"--", "-n", "-k"});
  spawn(dry, in_.repo, out, 60, &cancel_, nullptr, [this](const char *p, size_t n) { on_build(p, n, true); });
#endif
  {
    std::lock_guard<std::mutex> l(mu_);
    building_ = true;
    build_start_ = std::chrono::steady_clock::now();
  }
  args.insert(args.end(), {"-j", std::to_string(jobs)});
  // Slow computers can need over an hour when llama.cpp itself has to be rebuilt.
  bool ok = run(args, out, 4 * 3600, true) == 0;
  std::lock_guard<std::mutex> l(mu_);
  building_ = false;
  return ok;
}

bool Updater::await_release(const string &commit, const std::function<int()> &fetch) {
  if (waited_ || wait_ms_ <= 0) return false;
  waited_ = true;
  string out;
  if (releases_.empty()) {
    if (git({"show", commit + ":.github/workflows/release.yml"}, out) != 0 || !release_branch(out, in_.upstream)) return false;
    if (git({"log", "-1", "--format=%ct", commit}, out) != 0) return false;
    long long age = (long long)std::time(nullptr) - std::atoll(out.c_str());
    // One question to GitHub's API, which allows few. Without an answer, judge by the commit's age.
    int running = -1;
    if (run({"curl", "-q", "-fsS", "--proto", "=https", "--connect-timeout", "5", "--max-time", "10", "--max-filesize",
             "262144", "--", release_run_url(commit)}, out, 15) == 0)
      running = release_running(out);
    if (running == 2) return fetch() == 0;
    // A run can take a moment to appear after a push.
    if (running == 0 && out.find("\"completed\"") == string::npos && age < 120) running = 1;
    if (running == 0 || (running < 0 && age > 600)) return false;
  }
  std::ofstream(log_, std::ios::app) << "Waiting for GitHub to publish the prebuilt update.\n";
  auto start = std::chrono::steady_clock::now();
  auto waited = [&] {
    return (long long)std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::steady_clock::now() - start).count();
  };
  for (int round = 1; waited() < wait_ms_; round++) {
    long long next = std::min<long long>(waited() + poll_ms_, wait_ms_);
    while (waited() < next) {
      if (cancel_) return false;
      char b[16];
      int s = (int)(waited() / 1000);
      std::snprintf(b, sizeof b, " %d:%02d", s / 60, s % 60);
      stage(string("waiting for GitHub to build this update...") + b);
      std::this_thread::sleep_for(std::chrono::milliseconds(std::min(200, poll_ms_)));
    }
    if (fetch() == 0) return true;
    // A newer push cancels the build of this one.
    if ((round % 2 == 0 || !releases_.empty()) &&
        git({"ls-remote", "--heads", in_.remote, "refs/heads/" + in_.upstream}, out, 20) == 0 &&
        is_sha(out.substr(0, 40)) && out.compare(0, commit.size(), commit) != 0) {
      std::ofstream(log_, std::ios::app) << "A newer version was pushed, so this one will not be published.\n";
      return false;
    }
  }
  return false;
}

// Prebuilt updates exist for 64-bit Linux (gzip files) and 64-bit Windows (zip files).
#if defined(_WIN32) && (defined(__x86_64__) || defined(_M_X64))
#define DAN_PREBUILT 1
#elif defined(__linux__) && defined(__x86_64__)
#define DAN_PREBUILT 1
#endif

string Updater::fetch_prebuilt(const string &commit, const string &gpu, const string &file) {
#ifndef DAN_PREBUILT
  (void)commit, (void)gpu, (void)file;
  return "there are no prebuilt updates for this system.";
#else
  if (gpu != "off" && gpu != "vulkan") return "there is no prebuilt " + gpu + " version.";
  string out, base = release_url(commit), proto = "=https";
  if (!releases_.empty()) {
    base = releases_ + "/dan-" + commit + "/", proto = "=http,file";
  } else if (git({"config", "--get", "remote." + in_.remote + ".url"}, out) != 0 || !release_remote(out)) {
    return "this repository publishes no prebuilt updates.";
  }

#ifdef _WIN32
  // The two platforms publish separate manifests so one cannot be mistaken for the other.
  const string list = "manifest-windows.txt", ext = ".zip";
#else
  const string list = "manifest.txt", ext = ".gz";
#endif
  const string dir = data_dir_ + "/prebuilt";
  std::error_code ec;
  fs::remove_all(dir, ec);
  fs::create_directories(dir, ec);
  int tries = 0;
  auto get = [&](const string &name, long long max, int secs, bool again = false) {
    // GitHub briefly remembers a 404 for a URL, so a retry asks with a new one.
    string url = base + name;
    if (again && base.rfind("file:", 0) != 0) url += "?try=" + std::to_string((long long)std::time(nullptr)) + "-" + std::to_string(++tries);
    return run({"curl", "-q", "-fsSL", "--proto", proto, "--proto-redir", proto, "--connect-timeout", "10", "--max-time",
                std::to_string(secs), "--max-filesize", std::to_string(max), "-w", "%{http_code}\\n", "-o", dir + "/" + name, "--", url},
               out, secs + 10, true) == 0;
  };
  auto manifest = [&] { return get(list, 65536, 30, true) ? 0 : 1; };
  if (!get(list, 65536, 30)) {
    // Only a missing file can mean the release is still being built.
    out = trim(out);
    bool missing = out.size() >= 3 && out.compare(out.size() - 3, 3, "404") == 0;
    if (!releases_.empty() && base.rfind("file:", 0) == 0) missing = true;
    if (!missing || !await_release(commit, manifest)) return "no prebuilt update is published for this version yet.";
  }
  Manifest m;
  std::ifstream mf(dir + "/" + list, std::ios::binary);
  std::stringstream text;
  text << mf.rdbuf();
  if (!parse_manifest(text.str(), m)) return "the prebuilt update's manifest could not be read.";
  if (m.commit != commit) return "the prebuilt update is for another version.";
#ifndef _WIN32
  if (!version_at_least(glibc_version(), m.glibc)) return "the prebuilt update needs glibc " + m.glibc + ".";
#endif
  const Prebuilt *b = pick_prebuilt(m, gpu, cpu_flags());
  if (!b) return "no prebuilt update fits this computer.";
  if (b->file.size() <= ext.size() || b->file.compare(b->file.size() - ext.size(), ext.size(), ext) != 0)
    return "the prebuilt update has an unknown format.";

  stage("downloading update (" + b->level + ")...");
  string packed = dir + "/" + b->file;
#ifdef _WIN32
  string unpacked = dir + "/matrixchat.exe";
#else
  string unpacked = packed.substr(0, packed.size() - ext.size());
#endif
  if (!get(b->file, b->size, 300) && (cancel_ || !get(b->file, b->size, 300, true))) return "could not download the prebuilt update.";
  if ((int64_t)fs::file_size(packed, ec) != b->size || ec || file_sha256(packed, &cancel_) != b->sha256)
    return "the prebuilt update failed its SHA-256 check.";
#ifdef _WIN32
  // Windows 10 and later ship tar.exe, which reads zip files. Use that copy, not one found on PATH.
  const char *root = std::getenv("SystemRoot");
  string tar = string(root && *root ? root : "C:\\Windows") + "\\System32\\tar.exe";
  if (run({tar, "-xf", packed, "-C", dir, "matrixchat.exe"}, out, 120, true) != 0 || !fs::exists(unpacked, ec))
    return "could not unpack the prebuilt update.";
#else
  if (run({"gzip", "-d", "-f", packed}, out, 60, true) != 0) return "could not unpack the prebuilt update.";
#endif
  chmod(unpacked.c_str(), 0700);
  if (run({unpacked, "--version"}, out, 20, true) != 0 || out.find("matrixchat") == string::npos)
    return "the prebuilt update did not start on this computer.";
  if (!copy_binary(unpacked, file)) return "could not save the prebuilt update.";
  std::ofstream(log_, std::ios::app) << "Using prebuilt " << b->file << "\n";
  return "";
#endif
}

string Updater::progress() {
  std::lock_guard<std::mutex> l(mu_);
  if (!building_) return stage_;
  auto secs = std::chrono::duration_cast<std::chrono::seconds>(std::chrono::steady_clock::now() - build_start_).count();
  return stage_ + " " + progress_.text((int)secs);
}

void Updater::finish(const string &msg, bool installed) {
  std::lock_guard<std::mutex> l(mu_);
  message_ = msg;
  installed_ = installed;
  stage_.clear();
  state_ = installed ? UpdateState::Ready : UpdateState::Idle;
}

string Updater::poll(bool &installed) {
  std::lock_guard<std::mutex> l(mu_);
  installed = installed_;
  installed_ = false;
  string m;
  m.swap(message_);
  return m;
}

void Updater::check() {
  if (in_.repo.empty() || state_ != UpdateState::Idle) return;
  if (thread_.joinable()) thread_.join();
  state_ = UpdateState::Checking;
  thread_ = std::thread([this] { do_check(); });
}

void Updater::do_check() {
  string out;
  if (git({"ls-remote", "--heads", in_.remote, "refs/heads/" + in_.upstream}, out, 20) != 0) return finish("", false);
  string sha = out.substr(0, out.find_first_of(" \t\n"));
  if (!is_sha(sha) || sha == in_.commit) return finish("", false);
  // A local build that is ahead of the remote is not out of date.
  if (git({"merge-base", "--is-ancestor", sha, in_.commit}, out, 10) == 0) return finish("", false);
  string b = shown_branch(in_.branch);
  finish("An update is available" + (b.empty() ? "" : " on " + b) + ". Type /update to install it.", false);
}

string Updater::rebuild(const string &gpu) {
  if (in_.repo.empty()) return "This copy of DAN was not installed from a git branch. Run GPU=" + gpu + " ./setup.sh from the repository.";
  if (state_ == UpdateState::Building || state_ == UpdateState::Ready) return "Wait for the current update to finish.";
  if (thread_.joinable()) {
    cancel_ = true;
    thread_.join();
    cancel_ = false;
    bool ignored;
    poll(ignored);
  }
  stage("preparing rebuild...");
  state_ = UpdateState::Building;
  thread_ = std::thread([this, gpu] { do_update(gpu); });
  return "";
}

string Updater::start(bool add_gpu) {
#ifdef _WIN32
  if (in_.repo.empty()) return "This copy of DAN was not installed from a git branch. Clone the repository and run setup.cmd.";
#else
  if (in_.repo.empty()) return "This copy of DAN was not installed from a git branch. Run ./setup.sh from the repository.";
#endif
  if (state_ == UpdateState::Building) return "An update is already in progress.";
  if (state_ == UpdateState::Ready) return "The update is ready and will restart the app when it is idle.";
  if (state_ == UpdateState::Checking) {
    cancel_ = true;
    thread_.join();
    cancel_ = false;
    bool ignored;
    poll(ignored);
  }
  if (thread_.joinable()) thread_.join();
  add_gpu_ = add_gpu;
  stage("checking for updates...");
  state_ = UpdateState::Building;
  thread_ = std::thread([this] { do_update(); });
  return "";
}

string Updater::verify_repo() {
  std::error_code ec;
  if (!fs::exists(in_.repo + "/.git", ec)) return "The source folder " + in_.repo + " is missing.";
  string out;
  if (git({"symbolic-ref", "--quiet", "--short", "HEAD"}, out) != 0 || out != in_.branch) {
    string b = shown_branch(in_.branch);
    return "The source folder is no longer on " + (b.empty() ? "" : b + ", ") + "the branch this app was installed from.";
  }
  if (git({"status", "--porcelain", "--untracked-files=no"}, out) != 0) return "Could not read the source folder.";
  if (!out.empty()) return "The source folder has local changes. Commit or discard them before updating.";
  return "";
}

void Updater::do_update(const string &gpu) {
  auto fail = [&](const string &why) {
    finish((gpu.empty() ? "Update failed: " : "Rebuild failed: ") + why + " The current version is still installed.", false);
  };
  string err = verify_repo();
  if (!err.empty()) return fail(err);
  string head, out;
  if (git({"rev-parse", "HEAD"}, head) != 0 || !is_sha(head)) return fail("Could not read the current version.");

  string target = head;
  if (gpu.empty()) {
  stage("downloading update...");
  string ref = "refs/remotes/" + in_.remote + "/" + in_.upstream;
  if (git({"fetch", "--quiet", in_.remote, "+refs/heads/" + in_.upstream + ":" + ref}, out, 180) != 0)
  {
    if (out.find("Permission denied") != string::npos)
      return fail("the source folder " + in_.repo + " is not writable by you (it was probably set up as Administrator). Make it writable or run setup.cmd again from a normal window. " + tail_of(out, 200));
    return fail("could not download " + (shown_branch(in_.upstream).empty() ? string("the update") : in_.upstream) + ". " + tail_of(out, 200));
  }
  if (git({"rev-parse", ref}, target) != 0 || !is_sha(target)) return fail("could not read the downloaded version.");
  string b = shown_branch(in_.branch), current = b.empty() ? "DAN is up to date." : "DAN is up to date (" + b + ").";
  if (target == in_.commit) return finish(current, false);
  if (git({"merge-base", "--is-ancestor", target, in_.commit}, out) == 0)
    return finish(current, false);
  }
  if (target != head) {
    if (git({"merge-base", "--is-ancestor", head, target}, out) != 0)
      return fail("the source folder has commits that are not on " + (shown_branch(in_.upstream).empty() ? string("the remote branch") : in_.upstream) + ".");
    if (git({"merge", "--ff-only", "--quiet", target}, out) != 0) return fail("could not apply the update. " + tail_of(out, 200));
  }

#ifdef _WIN32
  string built = in_.repo + "/build/matrixchat.exe";
#else
  string built = in_.repo + "/build/matrixchat";
#endif
  string old_gpu = "off";
  {
    std::ifstream cache(in_.repo + "/build/CMakeCache.txt");
    for (string l; std::getline(cache, l);)
      if (l.rfind("MATRIXCHAT_GPU:", 0) == 0 && l.find('=') != string::npos) old_gpu = trim(l.substr(l.find('=') + 1));
  }
  // A prebuilt update can leave the build folder set up for another backend.
  string cached_gpu = old_gpu;
  if (!gpu_.empty()) old_gpu = gpu_;
  string fetched = exe_ + ".download";
  string previous = exe_ + ".previous";
  string backup = exe_ + ".backup";
  auto undo = [&](const string &why) {
    // Put the source folder back even if the app is closing.
    string o;
    if (target != head) spawn({"git", "reset", "--keep", "--quiet", head}, in_.repo, o, 30, nullptr, nullptr);
    if (!gpu.empty()) spawn({"cmake", "-S", ".", "-B", "build", "-DMATRIXCHAT_GPU=" + old_gpu}, in_.repo, o, 600, nullptr, nullptr);
    std::error_code ec;
    if (exe_ == built && fs::exists(backup, ec)) fs::rename(backup, exe_, ec);
    fs::remove(backup, ec);
    fs::remove(fetched, ec);
    fail(why);
  };
  if (!copy_binary(exe_, backup)) return undo("could not save a copy of the current version.");

  std::ofstream(log_, std::ios::trunc);
  waited_ = false;
  std::vector<string> conf = {"cmake", "-S", ".", "-B", "build", "-DCMAKE_BUILD_TYPE=Release"};
  if (!gpu.empty()) conf.push_back("-DMATRIXCHAT_GPU=" + gpu);
  else if (cached_gpu != old_gpu) conf.push_back("-DMATRIXCHAT_GPU=" + old_gpu);
  string source = built;
  auto prebuilt = [&](const string &kind) {
    stage("looking for a prebuilt update...");
    string why = fetch_prebuilt(target, kind, fetched);
    std::error_code ec;
    fs::remove_all(data_dir_ + "/prebuilt", ec);
    if (why.empty()) source = fetched;
    else std::ofstream(log_, std::ios::app) << "Building from source: " << why << "\n";
    stage(why.empty() ? "checking update..." : "building update...");
    return why.empty();
  };
  bool ok = false;
  if (gpu.empty() && add_gpu_ && old_gpu == "off") {
    std::ofstream(data_dir_ + "/gpu-build");
    ok = prebuilt("vulkan");
    if (!ok) {
      stage("building update with GPU support...");
      std::vector<string> g = conf;
      g.push_back("-DMATRIXCHAT_GPU=vulkan");
      ok = build(g) && run({built, "--version"}, out, 20, true) == 0 && out.find("matrixchat") != string::npos;
    }
    if (!ok) {
      string o;
      spawn({"cmake", "-S", ".", "-B", "build", "-DMATRIXCHAT_GPU=off"}, in_.repo, o, 600, nullptr, nullptr);
      conf.push_back("-DMATRIXCHAT_GPU=off");
      stage("building update...");
    }
  }
  if (!ok) ok = prebuilt(gpu.empty() ? old_gpu : gpu);
  if (!ok && !build(conf)) return undo("the build failed. Details are in " + log_ + ".");
  if (run({source, "--version"}, out, 20, true) != 0 || out.find("matrixchat") == string::npos)
    return undo("the new version did not start. Details are in " + log_ + ".");

  stage("installing update...");
  std::error_code ec;
  if (exe_ != source && !copy_binary(source, exe_)) return undo("could not install the new version.");
  fs::remove(fetched, ec);
  fs::rename(backup, previous, ec);
  in_.previous = in_.commit;
  in_.commit = target;
  save_install(data_dir_, in_);
  finish(gpu.empty() ? "Update installed. DAN will restart when it is idle." : "Rebuilt DAN. It will restart when it is idle.", true);
}

string Updater::rollback() {
  if (state_ == UpdateState::Building || state_ == UpdateState::Ready) return "Wait for the current update to finish.";
  if (thread_.joinable()) {
    cancel_ = true;
    thread_.join();
    cancel_ = false;
    bool ignored;
    poll(ignored);
  }
  string previous = exe_ + ".previous";
  if (in_.repo.empty() || !file_exists(previous)) return "There is no previous version to restore.";
  string err = verify_repo();
  if (!err.empty()) return err;
  string out, head;
  if (git({"rev-parse", "HEAD"}, head) != 0 || head != in_.commit) return "The source folder has changed since the update.";
  if (!in_.previous.empty() && git({"reset", "--keep", "--quiet", in_.previous}, out) != 0)
    return "Could not restore the previous source version.";
  string swap = exe_ + ".backup";
  if (!copy_binary(exe_, swap) || !copy_binary(previous, exe_)) {
    std::error_code ec;
    fs::remove(swap, ec);
    git({"reset", "--keep", "--quiet", head}, out);
    return "Could not restore the previous version.";
  }
  std::error_code ec;
  fs::rename(swap, previous, ec);
  std::swap(in_.commit, in_.previous);
  save_install(data_dir_, in_);
  state_ = UpdateState::Ready;
  return "";
}
