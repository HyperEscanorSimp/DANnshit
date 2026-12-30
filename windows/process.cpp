#include "win.h"

#include <fcntl.h>
#include <io.h>

#include <algorithm>
#include <cstring>
#include <map>
#include <memory>
#include <mutex>
#include <thread>

using namespace dan;

// As in dan_win.h, which this file does not include.
#ifndef SIGSTOP
#define SIGCONT 18
#define SIGSTOP 19
#endif

namespace {

struct Child {
  HANDLE proc = nullptr, job = nullptr;
  std::thread helper;
  std::atomic<bool> stop{false};
  std::atomic<int> code{0};
  std::atomic<bool> done{false};
  int killed = 0;
};
std::mutex mu;
std::map<int, std::shared_ptr<Child>> kids;
int next_helper = 0x40000000;

std::shared_ptr<Child> child(int pid) {
  std::lock_guard<std::mutex> l(mu);
  auto it = kids.find(pid);
  return it == kids.end() ? nullptr : it->second;
}

std::wstring quote(const std::wstring &a) {
  if (!a.empty() && a.find_first_of(L" \t\n\v\"") == std::wstring::npos) return a;
  std::wstring o = L"\"";
  size_t bs = 0;
  for (wchar_t c : a) {
    if (c == L'\\') {
      bs++;
      continue;
    }
    if (c == L'"') o.append(bs * 2 + 1, L'\\');
    else o.append(bs, L'\\');
    bs = 0;
    o += c;
  }
  o.append(bs * 2, L'\\');
  return o + L"\"";
}

bool file(const std::wstring &w) {
  DWORD a = GetFileAttributesW(w.c_str());
  return a != INVALID_FILE_ATTRIBUTES && !(a & FILE_ATTRIBUTE_DIRECTORY);
}

std::wstring with_exe(const std::wstring &w) {
  if (w.empty()) return w;
  if (file(w) && w.size() > 4 && _wcsicmp(w.c_str() + w.size() - 4, L".exe") == 0) return w;
  if (file(w + L".exe")) return w + L".exe";
  return L"";
}

void (*wake_handler)(int) = nullptr;

std::wstring wake_name(DWORD pid) { return L"Local\\matrixchat-wake-" + std::to_wstring(pid); }

}  // namespace

std::wstring dan::browser_exe(const std::string &name) {
  static const char *const map[][2] = {{"firefox", "firefox.exe"}, {"google-chrome", "chrome.exe"}, {"brave-browser", "brave.exe"},
                                       {"microsoft-edge", "msedge.exe"}, {"vivaldi", "vivaldi.exe"}, {"opera", "opera.exe"},
                                       {"librewolf", "librewolf.exe"}, {"waterfox", "waterfox.exe"}, {"floorp", "floorp.exe"},
                                       {"zen-browser", "zen.exe"}, {"tailscale", "tailscale.exe"}};
  for (auto &m : map) {
    if (name != m[0]) continue;
    if (name == "tailscale") return with_exe(wide(env_var("ProgramFiles")) + L"\\Tailscale\\tailscale.exe");
    std::wstring key = L"Software\\Microsoft\\Windows\\CurrentVersion\\App Paths\\" + wide(m[1]);
    for (HKEY root : {HKEY_CURRENT_USER, HKEY_LOCAL_MACHINE}) {
      wchar_t b[1024];
      DWORD n = sizeof b;
      if (RegGetValueW(root, key.c_str(), nullptr, RRF_RT_REG_SZ, nullptr, b, &n) == ERROR_SUCCESS) {
        std::wstring r = with_exe(b);
        if (!r.empty()) return r;
      }
    }
  }
  return L"";
}

std::wstring dan::find_exe(const std::string &name) {
  if (name.empty()) return L"";
  if (name.find('/') != std::string::npos || name.find('\\') != std::string::npos) {
    std::wstring r = with_exe(native(name));
    if (r.empty() && name.compare(0, 9, "/dev/dan/") == 0) r = browser_exe(name.substr(9));
    return r;
  }
  std::wstring n = wide(name);
  std::vector<std::wstring> dirs;
  std::wstring path = wide(env_var("PATH"));
  for (size_t b = 0; b <= path.size();) {
    size_t e = path.find(L';', b);
    if (e == std::wstring::npos) e = path.size();
    std::wstring d = path.substr(b, e - b);
    if (d.size() > 1 && d.front() == L'"') d = d.substr(1, d.size() - 2);
    if (d.size() >= 2 && d[1] == L':') dirs.push_back(d);
    b = e + 1;
  }
  for (auto &d : dirs) {
    std::wstring r = with_exe(d + L"\\" + n);
    if (!r.empty()) return r;
  }
  return L"";
}

static int start_helper(const std::string &name, std::vector<std::string> args, int out, bool detach) {
  auto c = std::make_shared<Child>();
  int fd = out >= 0 ? _dup(out) : -1;
  int pid;
  {
    std::lock_guard<std::mutex> l(mu);
    pid = next_helper++;
    if (!detach) kids[pid] = c;
  }
  c->helper = std::thread([c, name, args, fd] {
    std::string text;
    c->code = run_helper(name, args, text, c->stop);
    if (fd >= 0) {
      if (!text.empty()) _write(fd, text.data(), (unsigned)text.size());
      _close(fd);
    }
    c->done = true;
  });
  if (detach) {
    c->helper.join();
    if (c->code) return errno = ENOENT, -1;
    return 0;
  }
  return pid;
}

int dan_spawn(char *const argv[], const char *dir, int out, int flags) {
  std::vector<std::string> args;
  for (int i = 0; argv[i]; i++) args.push_back(argv[i]);
  if (args.empty()) return errno = EINVAL, -1;
  bool detach = flags & 1;
  std::string h = helper_name(args[0]);
  if (!h.empty()) return start_helper(h, args, out, detach);

  std::wstring exe, cmd;
  if (args[0] == "/bin/sh" && args.size() == 3 && args[1] == "-c") {
    exe = wide(env_var("SystemRoot")) + L"\\System32\\cmd.exe";
    cmd = quote(exe) + L" /d /s /c \"chcp 65001>nul & " + wide(args[2]) + L"\"";
  } else {
    exe = find_exe(args[0]);
    if (exe.empty()) return errno = ENOENT, -1;
    cmd = quote(exe);
    bool self = lower(to_unix(exe)) == lower(self_path());
    for (size_t i = 1; i < args.size(); i++) {
      std::string a = args[i];
      if (!self) a = native_arg(a);
      cmd += L" " + quote(wide(a));
    }
  }
  std::wstring cwd = dir && *dir ? native(dir) : L"";
  if (dir && *dir && cwd.empty()) return errno = ENOENT, -1;

  std::wstring envblock;
  if (flags & 2) {
    std::map<std::wstring, std::wstring> env;
    wchar_t *e = GetEnvironmentStringsW();
    for (wchar_t *p = e; *p; p += wcslen(p) + 1) {
      std::wstring kv = p;
      size_t eq = kv.find(L'=', 1);
      if (eq == std::wstring::npos) continue;
      std::wstring k = kv.substr(0, eq);
      for (auto &ch : k) ch = towupper(ch);
      env[k] = kv;
    }
    FreeEnvironmentStringsW(e);
    env[L"GIT_TERMINAL_PROMPT"] = L"GIT_TERMINAL_PROMPT=0";
    env[L"GCM_INTERACTIVE"] = L"GCM_INTERACTIVE=never";
    env.emplace(L"GIT_SSH_COMMAND", L"GIT_SSH_COMMAND=ssh -o BatchMode=yes");
    env[L"LC_ALL"] = L"LC_ALL=C";
    for (auto &kv : env) envblock += kv.second + L'\0';
    envblock += L'\0';
  }

  STARTUPINFOEXW si{};
  si.StartupInfo.cb = sizeof si;
  PROCESS_INFORMATION pi{};
  DWORD cf = CREATE_UNICODE_ENVIRONMENT;
  if (detach) {
    si.StartupInfo.cb = sizeof(STARTUPINFOW);
    if (!CreateProcessW(exe.c_str(), &cmd[0], nullptr, nullptr, FALSE, cf | CREATE_NEW_PROCESS_GROUP, nullptr,
                        cwd.empty() ? nullptr : cwd.c_str(), &si.StartupInfo, &pi))
      return set_errno(GetLastError()), -1;
    CloseHandle(pi.hThread), CloseHandle(pi.hProcess);
    return 0;
  }

  SECURITY_ATTRIBUTES sa{sizeof sa, nullptr, TRUE};
  HANDLE nul = CreateFileW(L"NUL", GENERIC_READ | GENERIC_WRITE, FILE_SHARE_READ | FILE_SHARE_WRITE, &sa, OPEN_EXISTING, 0, nullptr);
  HANDLE o = nul;
  if (out >= 0) DuplicateHandle(GetCurrentProcess(), (HANDLE)_get_osfhandle(out), GetCurrentProcess(), &o, 0, TRUE, DUPLICATE_SAME_ACCESS);
  HANDLE list[2] = {nul, o};
  SIZE_T size = 0;
  InitializeProcThreadAttributeList(nullptr, 1, 0, &size);
  std::vector<char> attrs(size);
  si.lpAttributeList = (LPPROC_THREAD_ATTRIBUTE_LIST)attrs.data();
  InitializeProcThreadAttributeList(si.lpAttributeList, 1, 0, &size);
  UpdateProcThreadAttribute(si.lpAttributeList, 0, PROC_THREAD_ATTRIBUTE_HANDLE_LIST, list, (o == nul ? 1 : 2) * sizeof(HANDLE),
                            nullptr, nullptr);
  si.StartupInfo.dwFlags = STARTF_USESTDHANDLES;
  si.StartupInfo.hStdInput = nul;
  si.StartupInfo.hStdOutput = si.StartupInfo.hStdError = o;
  BOOL ok = CreateProcessW(exe.c_str(), &cmd[0], nullptr, nullptr, TRUE,
                           cf | CREATE_NO_WINDOW | CREATE_SUSPENDED | EXTENDED_STARTUPINFO_PRESENT,
                           envblock.empty() ? nullptr : &envblock[0], cwd.empty() ? nullptr : cwd.c_str(), &si.StartupInfo, &pi);
  DWORD e = GetLastError();
  DeleteProcThreadAttributeList(si.lpAttributeList);
  if (o != nul) CloseHandle(o);
  CloseHandle(nul);
  if (!ok) return set_errno(e), -1;

  auto c = std::make_shared<Child>();
  c->proc = pi.hProcess;
  c->job = CreateJobObjectW(nullptr, nullptr);
  JOBOBJECT_EXTENDED_LIMIT_INFORMATION li{};
  li.BasicLimitInformation.LimitFlags = JOB_OBJECT_LIMIT_KILL_ON_JOB_CLOSE;
  SetInformationJobObject(c->job, JobObjectExtendedLimitInformation, &li, sizeof li);
  AssignProcessToJobObject(c->job, pi.hProcess);
  ResumeThread(pi.hThread);
  CloseHandle(pi.hThread);
  std::lock_guard<std::mutex> l(mu);
  kids[(int)pi.dwProcessId] = c;
  return (int)pi.dwProcessId;
}

int dan_execv(const char *p, char *const argv[]) {
  std::wstring exe = find_exe(p);
  if (exe.empty()) return errno = ENOENT, -1;
  std::wstring cmd = quote(exe);
  for (int i = 1; argv[i]; i++) cmd += L" " + quote(wide(argv[i]));
  STARTUPINFOW si{};
  si.cb = sizeof si;
  PROCESS_INFORMATION pi{};
  if (!CreateProcessW(exe.c_str(), &cmd[0], nullptr, nullptr, FALSE, 0, nullptr, nullptr, &si, &pi))
    return set_errno(GetLastError()), -1;
  ExitProcess(0);
}

int kill(int pid, int sig) {
  if (sig == 10) {
    HANDLE e = OpenEventW(EVENT_MODIFY_STATE, FALSE, wake_name(pid).c_str());
    if (!e) return errno = ESRCH, -1;
    AllowSetForegroundWindow(pid);
    SetEvent(e);
    CloseHandle(e);
    return 0;
  }
  auto c = child(pid < 0 ? -pid : pid);
  if (!c) return errno = ESRCH, -1;
  if (sig == SIGSTOP || sig == SIGCONT) {
    typedef LONG(NTAPI * Fn)(HANDLE);
    Fn fn = (Fn)(void *)GetProcAddress(GetModuleHandleW(L"ntdll.dll"), sig == SIGSTOP ? "NtSuspendProcess" : "NtResumeProcess");
    if (!c->proc || !fn || fn(c->proc) < 0) return errno = EPERM, -1;
    return 0;
  }
  if (c->proc) {
    if (WaitForSingleObject(c->proc, 0) == WAIT_TIMEOUT) c->killed = sig;
    TerminateJobObject(c->job, 1);
  } else {
    c->stop = true;
  }
  return 0;
}

void dan_trim_memory() { SetProcessWorkingSetSize(GetCurrentProcess(), (SIZE_T)-1, (SIZE_T)-1); }

int waitpid(int pid, int *st, int) {
  auto c = child(pid);
  if (!c) return errno = ECHILD, -1;
  int code;
  if (c->proc) {
    WaitForSingleObject(c->proc, INFINITE);
    DWORD x = 0;
    GetExitCodeProcess(c->proc, &x);
    code = x > 255 ? 255 : (int)x;
    CloseHandle(c->job), CloseHandle(c->proc);
  } else {
    c->helper.join();
    code = c->code;
  }
  {
    std::lock_guard<std::mutex> l(mu);
    kids.erase(pid);
  }
  if (st) *st = c->killed ? c->killed : (code & 0xff) << 8;
  return pid;
}

struct siginfo_t {
  int si_pid;
};
int waitid(int, int pid, siginfo_t *si, int) {
  auto c = child(pid);
  if (!c) return errno = ECHILD, -1;
  bool done = c->proc ? WaitForSingleObject(c->proc, 0) == WAIT_OBJECT_0 : (bool)c->done;
  si->si_pid = done ? pid : 0;
  return 0;
}

struct sigaction {
  void (*sa_handler)(int);
  unsigned long long sa_mask;
  int sa_flags;
};
int sigaction(int sig, const struct sigaction *sa, struct sigaction *) {
  if (sig != 10 || !sa) return 0;
  static HANDLE ev = nullptr;
  wake_handler = sa->sa_handler;
  if (!ev) {
    ev = CreateEventW(nullptr, FALSE, FALSE, wake_name(GetCurrentProcessId()).c_str());
    std::thread([] {
      while (WaitForSingleObject(ev, INFINITE) == WAIT_OBJECT_0) wake_handler(10);
    }).detach();
  }
  return 0;
}
