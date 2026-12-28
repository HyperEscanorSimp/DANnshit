#include "desktop.h"

#include "models.h"
#include "store.h"

#include <csignal>
#include <cstdio>
#include <cstdlib>
#include <fcntl.h>
#include <sys/file.h>
#include <sys/prctl.h>
#include <sys/wait.h>
#include <unistd.h>
#include <vector>

using std::string;

static string escape_markup(const string &s) {
  string o;
  for (char c : s) {
    if (c == '&') o += "&amp;";
    else if (c == '<') o += "&lt;";
    else if (c == '>') o += "&gt;";
    else o += c;
  }
  return o;
}

void notify_desktop(const string &title, const string &body) {
  string b = body.size() > 240 ? body.substr(0, 237) + "..." : body;
  while (!b.empty() && ((unsigned char)b.back() & 0xC0) == 0x80) b.pop_back();
#ifdef _WIN32
  return dan_notify(title, dan_show_paths(b));
#endif
  std::vector<string> args;
  string ns = find_program("notify-send"), gd = find_program("gdbus");
  if (!ns.empty()) args = {ns, "-a", "DAN", "--", title, escape_markup(b)};
  else if (!gd.empty()) {
    auto q = [](const string &s) {
      string o = "'";
      for (char c : s) {
        if (c == '\'' || c == '\\') o += '\\';
        o += c;
      }
      return o + "'";
    };
    args = {gd, "call", "--session", "--timeout", "5", "--dest", "org.freedesktop.Notifications", "--object-path",
            "/org/freedesktop/Notifications", "--method", "org.freedesktop.Notifications.Notify", "DAN", "0", "''",
            q(title), q(escape_markup(b)), "[]", "{}", "8000"};
  } else return;
  std::vector<char *> argv;
  for (auto &a : args) argv.push_back(const_cast<char *>(a.c_str()));
  argv.push_back(nullptr);
  pid_t pid = fork();
  if (pid == 0) {
    // Fork again so the notifier is not left as a zombie of DAN.
    if (fork() == 0) {
      prctl(PR_SET_NO_NEW_PRIVS, 1, 0, 0, 0);
      int null = open("/dev/null", O_RDWR);
      dup2(null, 0), dup2(null, 1), dup2(null, 2);
      execv(argv[0], argv.data());
      _exit(127);
    }
    _exit(0);
  }
  if (pid > 0) waitpid(pid, nullptr, 0);
}

static int lock_fd = -1;
static volatile sig_atomic_t woken = 0;
static void on_wake(int) { woken = 1; }

bool claim_instance(const string &data_dir) {
  if (lock_fd >= 0) return true;
  int fd = open((data_dir + "/instance.lock").c_str(), O_RDWR | O_CREAT | O_CLOEXEC | O_NOFOLLOW, 0600);
  if (fd < 0) return false;
  if (flock(fd, LOCK_EX | LOCK_NB) != 0) {
    close(fd);
    return false;
  }
  struct sigaction sa {};
  sa.sa_handler = on_wake;
  sigemptyset(&sa.sa_mask);
  sa.sa_flags = SA_RESTART;
  sigaction(SIGUSR1, &sa, nullptr);
  string p = std::to_string(getpid()) + "\n";
  if (ftruncate(fd, 0) != 0 || pwrite(fd, p.data(), p.size(), 0) < 0) {
    close(fd);
    return false;
  }
  lock_fd = fd;
  return true;
}

void release_instance() {
  if (lock_fd < 0) return;
  if (ftruncate(lock_fd, 0) != 0) {}
  close(lock_fd);
  lock_fd = -1;
}

bool wake_instance(const string &data_dir) {
  int fd = open((data_dir + "/instance.lock").c_str(), O_RDWR | O_CLOEXEC | O_NOFOLLOW);
  if (fd < 0) return false;
  bool held = flock(fd, LOCK_EX | LOCK_NB) != 0;
  char buf[32] = {0};
  ssize_t n = pread(fd, buf, sizeof buf - 1, 0);
  close(fd);
  int pid = n > 0 ? std::atoi(buf) : 0;
  if (!held || pid <= 1 || pid == getpid()) return false;
  // Only signal another copy of this program.
  char exe[4096];
  ssize_t k = readlink(("/proc/" + std::to_string(pid) + "/exe").c_str(), exe, sizeof exe - 1);
  if (k <= 0) return false;
  exe[k] = 0;
  if (base_name(exe).rfind("matrixchat", 0) != 0) return false;
  return kill(pid, SIGUSR1) == 0;
}

bool wake_requested() {
  if (!woken) return false;
  woken = 0;
  return true;
}
