// Included ahead of every shared DAN source on Windows. Declares the POSIX
// calls those sources use; windows/*.cpp implements them with Win32.
#pragma once
#ifndef _FILE_OFFSET_BITS
#define _FILE_OFFSET_BITS 64
#endif
#define _CRT_NONSTDC_NO_WARNINGS
#include <sys/types.h>
#include <sys/stat.h>
#include <sys/time.h>
#include <fcntl.h>
#include <io.h>
#include <direct.h>
#include <process.h>
#include <unistd.h>
#include <signal.h>
#include <time.h>
#include <errno.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <stdint.h>

#include <algorithm>
#include <atomic>
#include <chrono>
#include <condition_variable>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <ctime>
#include <deque>
#include <filesystem>
#include <fstream>
#include <functional>
#include <map>
#include <memory>
#include <mutex>
#include <random>
#include <set>
#include <sstream>
#include <string>
#include <system_error>
#include <thread>
#include <unordered_map>
#include <vector>

#include "dan_fs.h"

#define O_CLOEXEC 0x1000000
#define O_NOFOLLOW 0x2000000
#define O_NONBLOCK 0x4000000
#define F_GETFL 3
#define F_SETFL 4

struct dan_stat {
  unsigned long long st_dev, st_ino;
  unsigned st_mode, st_nlink;
  long long st_size;
  struct timespec st_mtim;
  time_t st_mtime;
};
int dan_stat(const char *p, struct dan_stat *s);
int dan_fstat(int fd, struct dan_stat *s);
int lstat(const char *p, struct dan_stat *s);
#define stat dan_stat
#define fstat dan_fstat
#undef S_ISREG
#undef S_ISDIR
#undef S_ISLNK
#undef S_IFMT
#undef S_IFREG
#undef S_IFDIR
#undef S_IFLNK
#define S_IFMT 0170000
#define S_IFREG 0100000
#define S_IFDIR 0040000
#define S_IFLNK 0120000
#define S_ISREG(m) (((m) & S_IFMT) == S_IFREG)
#define S_ISDIR(m) (((m) & S_IFMT) == S_IFDIR)
#define S_ISLNK(m) (((m) & S_IFMT) == S_IFLNK)

#undef access
int dan_access(const char *p, int mode);
#define access dan_access
int dan_mkdir(const char *p, int mode);
#define mkdir dan_mkdir
int dan_chmod(const char *p, int mode);
#define chmod dan_chmod
int dan_unlink(const char *p);
#define unlink dan_unlink
int dan_chdir(const char *p);
#define chdir dan_chdir
char *dan_getenv(const char *k);
#define getenv dan_getenv
namespace std {
using ::dan_getenv;
}
int setenv(const char *k, const char *v, int overwrite);
int dan_execv(const char *p, char *const argv[]);
#define execv dan_execv
#define execvp dan_execv
#undef popen
#undef pclose
FILE *dan_popen(const char *cmd, const char *mode);
int dan_pclose(FILE *f);
#define popen dan_popen
#define pclose dan_pclose

char *realpath(const char *p, char *out);
ssize_t readlink(const char *p, char *buf, size_t n);
ssize_t pread(int fd, void *buf, size_t n, long long at);
ssize_t pwrite(int fd, const void *buf, size_t n, long long at);
int pipe2(int fd[2], int flags);
int fcntl(int fd, int cmd, ...);
int flock(int fd, int op);
#define LOCK_EX 2
#define LOCK_NB 4
inline int getuid() { return 1000; }
inline int geteuid() { return 1000; }
#define _SC_NPROCESSORS_ONLN 84
inline long sysconf(int) { return (long)std::max(1u, std::thread::hardware_concurrency()); }
int gethostname(char *name, size_t n) __asm__("dan_gethostname");
ssize_t getrandom(void *buf, size_t n, unsigned flags);
struct tm *localtime_r(const time_t *t, struct tm *out);

struct statvfs {
  unsigned long long f_bavail, f_frsize;
};
int statvfs(const char *p, struct statvfs *v);

struct pollfd {
  int fd;
  short events, revents;
};
#define POLLIN 1
#define POLLOUT 4
int poll(struct pollfd *fds, unsigned long long n, int ms) __asm__("dan_poll");

// Signals and processes.
#define SIGKILL 9
#define SIGUSR1 10
#define SIGHUP SIGBREAK
#define SIGPIPE 13
#define SIGCONT 18
#define SIGSTOP 19
// Lets Windows hand DAN's memory to other programs; DAN reads it back when it is next used.
void dan_trim_memory();
#define SIG_SETMASK 2
#define SA_RESTART 0x10000000
typedef unsigned long long sigset_t;
struct sigaction {
  void (*sa_handler)(int);
  sigset_t sa_mask;
  int sa_flags;
};
int sigaction(int sig, const struct sigaction *sa, struct sigaction *old);
inline int sigemptyset(sigset_t *s) { return *s = 0, 0; }
inline int sigprocmask(int, const sigset_t *, sigset_t *) { return 0; }
int kill(int pid, int sig);
int waitpid(int pid, int *st, int flags);
struct siginfo_t {
  int si_pid;
};
#define P_PID 1
#define WNOHANG 1
#define WEXITED 4
#define WNOWAIT 0x1000000
int waitid(int type, int pid, siginfo_t *si, int flags);
#define WIFEXITED(s) (((s) & 0x7f) == 0)
#define WEXITSTATUS(s) (((s) >> 8) & 0xff)
#define WIFSIGNALED(s) (((s) & 0x7f) != 0)
#define WTERMSIG(s) ((s) & 0x7f)
#define PR_SET_PDEATHSIG 1
#define PR_SET_NO_NEW_PRIVS 38
inline int prctl(int, ...) { return 0; }
inline int setpgid(int, int) { return 0; }
inline int setsid() { return 0; }
inline int fork() { return errno = ENOSYS, -1; }

// Starts a program. `out` receives its stdout and stderr, or -1 for none.
enum { DAN_DETACH = 1, DAN_QUIET_GIT = 2 };
int dan_spawn(char *const argv[], const char *dir, int out, int flags = 0);

// Hooks used by the few shared sources that differ on Windows.
std::string dan_user_path(const std::string &p);
std::string dan_true_case(const std::string &p);
// Text with DAN's internal paths written the Windows way, such as C:\Users\me.
std::string dan_show_paths(const std::string &text);
// A command argument with Windows paths written the way DAN keeps them.
std::string dan_read_paths(const std::string &text);
bool dan_find_app(const std::string &want, std::string &label, std::vector<std::string> &argv);
void dan_notify(const std::string &title, const std::string &body);
bool dan_gpu_present();


#define RTLD_NOW 2
void *dlopen(const char *name, int flags);
void *dlsym(void *lib, const char *name);
