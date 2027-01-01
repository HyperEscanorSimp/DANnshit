#include "win.h"

#define DAN_WIN_IMPL
#include "include/dan_fs.h"

#include <bcrypt.h>
#include <cpuid.h>
#include <fcntl.h>
#include <io.h>
#include <winioctl.h>

#include <algorithm>
#include <cctype>
#include <cstdarg>
#include <cstdio>
#include <cstring>
#include <map>
#include <mutex>

namespace dan {

std::wstring wide(const std::string &s) {
  if (s.empty()) return L"";
  int n = MultiByteToWideChar(CP_UTF8, 0, s.data(), (int)s.size(), nullptr, 0);
  std::wstring w(n, 0);
  MultiByteToWideChar(CP_UTF8, 0, s.data(), (int)s.size(), &w[0], n);
  return w;
}

std::string utf8(const std::wstring &s) {
  if (s.empty()) return "";
  int n = WideCharToMultiByte(CP_UTF8, 0, s.data(), (int)s.size(), nullptr, 0, nullptr, nullptr);
  std::string o(n, 0);
  WideCharToMultiByte(CP_UTF8, 0, s.data(), (int)s.size(), &o[0], n, nullptr, nullptr);
  return o;
}

std::string lower(std::string s) {
  for (char &c : s) c = (char)tolower((unsigned char)c);
  return s;
}

static std::wstring wenv(const wchar_t *k) {
  DWORD n = GetEnvironmentVariableW(k, nullptr, 0);
  if (!n) return L"";
  std::wstring v(n, 0);
  n = GetEnvironmentVariableW(k, v.data(), n);
  v.resize(n);
  return v;
}

std::string env_var(const char *name) { return utf8(wenv(wide(name).c_str())); }

static std::wstring profile() {
  std::wstring p = wenv(L"USERPROFILE");
  if (p.size() < 3 || p[1] != L':') p = wenv(L"SystemDrive") + L"\\";
  if (p.size() < 3) p = L"C:\\";
  return p;
}

static wchar_t root_drive() {
  static wchar_t d = towupper(profile()[0]);
  return d;
}

static bool drive_prefix(const std::string &p) {
  return p.size() >= 3 && p[0] == '/' && isalpha((unsigned char)p[1]) && p[2] == ':' && (p.size() == 3 || p[3] == '/');
}

static bool bad_component(const std::string &c) {
  if (c.empty() || c == "." || c == "..") return false;
  if (c.back() == '.' || c.back() == ' ') return true;
  for (unsigned char ch : c)
    if (ch < 32 || strchr("\\:<>\"|?*", ch)) return true;
  std::string stem = lower(c.substr(0, c.find('.')));
  while (!stem.empty() && stem.back() == ' ') stem.pop_back();
  if (stem == "con" || stem == "prn" || stem == "aux" || stem == "nul" || stem == "conin$" || stem == "conout$") return true;
  if (stem.size() == 4 && (stem.compare(0, 3, "com") == 0 || stem.compare(0, 3, "lpt") == 0) && isdigit((unsigned char)stem[3]))
    return true;
  return false;
}

bool to_native(const std::string &path, std::wstring &out) {
  if (path.empty() || path.find('\0') != std::string::npos) return false;
  if (path == "/dev/null") return out = L"NUL", true;
  // Paths that are already native pass through.
  if (path.size() >= 2 && isalpha((unsigned char)path[0]) && path[1] == ':') return out = wide(path), true;
  std::string rest = path, pre;
  if (drive_prefix(path)) {
    pre = std::string(1, (char)toupper((unsigned char)path[1])) + ":\\";
    rest = path.size() > 4 ? path.substr(4) : "";
  } else if (path[0] == '/') {
    pre = std::string(1, (char)root_drive()) + ":\\";
    rest = path.substr(1);
  }
  for (size_t b = 0; b <= rest.size();) {
    size_t e = rest.find('/', b);
    if (e == std::string::npos) e = rest.size();
    if (bad_component(rest.substr(b, e - b))) return false;
    b = e + 1;
  }
  std::replace(rest.begin(), rest.end(), '/', '\\');
  out = wide(pre + rest);
  return true;
}

std::wstring native(const std::string &path) {
  std::wstring w;
  return to_native(path, w) ? w : L"";
}

std::string to_unix(const std::wstring &in) {
  std::string p = utf8(in);
  std::replace(p.begin(), p.end(), '\\', '/');
  if (p.compare(0, 4, "//?/") == 0) p.erase(0, 4);
  if (p.size() < 2 || !isalpha((unsigned char)p[0]) || p[1] != ':') return p;
  char d = (char)toupper((unsigned char)p[0]);
  std::string rest = p.substr(2);
  while (!rest.empty() && rest[0] == '/') rest.erase(0, 1);
  std::string o = d == (char)root_drive() ? "/" + rest : std::string("/") + d + ":" + (rest.empty() ? "" : "/" + rest);
  if (o.size() > 1 && o.back() == '/') o.pop_back();
  return o;
}

std::string native_arg(const std::string &arg) {
  size_t at = 0;
  if (arg.compare(0, 2, "--") == 0) {
    size_t eq = arg.find('=');
    if (eq == std::string::npos) return arg;
    at = eq + 1;
  }
  std::string p = arg.substr(at);
  if (p.size() < 2 || p[0] != '/' || p[1] == '/') return arg;
  if (!drive_prefix(p)) {
    size_t e = p.find('/', 1);
    if (e == std::string::npos) return arg;
    std::wstring top = native(p.substr(0, e));
    DWORD a = top.empty() ? INVALID_FILE_ATTRIBUTES : GetFileAttributesW(top.c_str());
    if (a == INVALID_FILE_ATTRIBUTES || !(a & FILE_ATTRIBUTE_DIRECTORY)) return arg;
  }
  std::wstring w;
  if (!to_native(p, w)) return arg;
  return arg.substr(0, at) + utf8(w);
}

std::string home_dir() { return to_unix(profile()); }

std::string self_path() {
  std::wstring b(32768, 0);
  b.resize(GetModuleFileNameW(nullptr, &b[0], (DWORD)b.size()));
  return to_unix(b);
}

void set_errno(DWORD e) {
  switch (e) {
    case ERROR_FILE_NOT_FOUND:
    case ERROR_PATH_NOT_FOUND:
    case ERROR_INVALID_DRIVE:
    case ERROR_INVALID_NAME:
    case ERROR_BAD_NETPATH:
    case ERROR_NOT_READY: errno = ENOENT; break;
    case ERROR_ACCESS_DENIED:
    case ERROR_SHARING_VIOLATION:
    case ERROR_LOCK_VIOLATION: errno = EACCES; break;
    case ERROR_FILE_EXISTS:
    case ERROR_ALREADY_EXISTS: errno = EEXIST; break;
    case ERROR_DIR_NOT_EMPTY: errno = ENOTEMPTY; break;
    case ERROR_NOT_SAME_DEVICE: errno = EXDEV; break;
    case ERROR_DISK_FULL: errno = ENOSPC; break;
    case ERROR_DIRECTORY: errno = ENOTDIR; break;
    default: errno = EIO;
  }
}

}  // namespace dan

using namespace dan;

static int fail() {
  set_errno(GetLastError());
  return -1;
}
static int enoent() { return errno = ENOENT, -1; }

// ---------- startup ----------

static struct Startup {
  Startup() {
    _set_fmode(_O_BINARY);
    HANDLE so = GetStdHandle(STD_OUTPUT_HANDLE), se = GetStdHandle(STD_ERROR_HANDLE);
    if (so && so != INVALID_HANDLE_VALUE && _fileno(stdout) >= 0) _setmode(_fileno(stdout), _O_BINARY);
    if (se && se != INVALID_HANDLE_VALUE && _fileno(stderr) >= 0) _setmode(_fileno(stderr), _O_BINARY);
    SetErrorMode(SEM_FAILCRITICALERRORS | SEM_NOOPENFILEERRORBOX);
    HANDLE out = GetStdHandle(STD_OUTPUT_HANDLE);
    if ((!out || out == INVALID_HANDLE_VALUE) && AttachConsole(ATTACH_PARENT_PROCESS)) {
      freopen("CONOUT$", "w", stdout);
      freopen("CONOUT$", "w", stderr);
    }
    // The build tools setup.ps1 downloaded, so /update can rebuild DAN.
    std::wstring list = wenv(L"LOCALAPPDATA") + L"\\matrixchat\\tools";
    if (FILE *f = _wfsopen(list.c_str(), L"rb", 0x40)) {
      char line[4096];
      std::wstring dirs;
      while (fgets(line, sizeof line, f)) {
        std::string d = line;
        while (!d.empty() && (d.back() == '\n' || d.back() == '\r')) d.pop_back();
        if (d.size() > 2 && d[1] == ':') dirs += wide(d) + L";";
      }
      fclose(f);
      if (!dirs.empty()) SetEnvironmentVariableW(L"PATH", (dirs + wenv(L"PATH")).c_str());
    }
    // A replaced executable from an earlier update can be deleted now.
    std::wstring self = native(self_path());
    DeleteFileW((self + L".old").c_str());
  }
} startup;

// ---------- environment ----------

static std::string unix_path_list() {
  std::string o = "/dev/dan";
  // Windows' own curl and tar come first.
  std::string sys = to_unix(wenv(L"SystemRoot") + L"\\System32");
  if (!drive_prefix(sys)) o += ":" + sys;
  std::wstring all = wenv(L"PATH");
  for (size_t b = 0; b <= all.size();) {
    size_t e = all.find(L';', b);
    if (e == std::wstring::npos) e = all.size();
    std::wstring d = all.substr(b, e - b);
    if (d.size() > 1 && d.front() == L'"' && d.back() == L'"') d = d.substr(1, d.size() - 2);
    if (d.size() >= 2 && d[1] == L':') {
      std::string u = to_unix(d);
      if (!drive_prefix(u)) o += ":" + u;
    }
    b = e + 1;
  }
  return o;
}

char *dan_getenv(const char *k) {
  static std::mutex mu;
  static std::map<std::string, std::string> cache;
  std::lock_guard<std::mutex> l(mu);
  std::string key = k;
  auto it = cache.find(key);
  if (it != cache.end()) return &it->second[0];
  std::string v;
  auto dir = [&](const wchar_t *name, const std::string &fallback) {
    std::wstring w = wenv(name);
    return w.size() >= 2 && w[1] == L':' ? to_unix(w) : fallback;
  };
  if (key == "HOME") v = home_dir();
  else if (key == "PATH") v = unix_path_list();
  else if (key == "XDG_CONFIG_HOME") v = dir(L"APPDATA", home_dir() + "/AppData/Roaming");
  else if (key == "XDG_DATA_HOME") v = dir(L"LOCALAPPDATA", home_dir() + "/AppData/Local");
  else {
    std::wstring w = wenv(wide(key).c_str());
    if (w.empty()) return nullptr;
    v = w.size() >= 3 && w[1] == L':' && (w[2] == L'\\' || w[2] == L'/') ? to_unix(w) : utf8(w);
  }
  return &(cache[key] = v)[0];
}

int setenv(const char *k, const char *v, int overwrite) {
  if (!overwrite && !env_var(k).empty()) return 0;
  return SetEnvironmentVariableW(wide(k).c_str(), wide(v).c_str()) ? 0 : fail();
}

std::string dan_user_path(const std::string &p) {
  std::string s = p;
  if (s.size() >= 2 && isalpha((unsigned char)s[0]) && s[1] == ':' && (s.size() == 2 || s[2] == '\\' || s[2] == '/'))
    return to_unix(wide(s));
  if (drive_prefix(s)) return to_unix(wide(s.substr(1)));
  if (s.find("://") == std::string::npos) std::replace(s.begin(), s.end(), '\\', '/');
  return s;
}

static bool present(const std::wstring &w);

static bool path_stop(char c) { return (unsigned char)c <= ' ' || strchr("\"'`<>|*?[]{};", c) != nullptr; }

static bool path_start(const std::string &s, size_t i) {
  if (i == 0) return true;
  char c = s[i - 1];
  return (unsigned char)c <= ' ' || strchr("\"'`(<[{=:,;*", c) != nullptr;
}

static bool drive_at(const std::string &s, size_t i) { return i + 1 < s.size() && isalpha((unsigned char)s[i]) && s[i + 1] == ':'; }

// The folders at the top of the home drive, in lower case and longest first.
static const std::vector<std::string> &top_dirs() {
  static const std::vector<std::string> dirs = [] {
    std::vector<std::string> out;
    WIN32_FIND_DATAW f;
    HANDLE h = FindFirstFileW((std::wstring(1, root_drive()) + L":\\*").c_str(), &f);
    if (h == INVALID_HANDLE_VALUE) return out;
    do {
      if (!(f.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY)) continue;
      std::string n = lower(utf8(f.cFileName));
      if (n != "." && n != "..") out.push_back(n);
    } while (FindNextFileW(h, &f));
    FindClose(h);
    std::sort(out.begin(), out.end(), [](const std::string &a, const std::string &b) { return a.size() > b.size(); });
    return out;
  }();
  return dirs;
}

static const char kCommands[] =
    " addon addons attach audio background backup backups brave character chat chats clear click code copy custom "
    "doubleclick download draw edit exit files find font foreground forget gpu help hf image listen memory model "
    "models music new notify now peer peers permission permissions persona personality profile queue quit remember "
    "remote retry rightclick save sfx skill skills sound speak split style suggest task tasks template theme tools "
    "update upgrade upload video vision voice web workflow workflows ";

static size_t path_word(const std::string &s, size_t i, size_t e) {
  int depth = 0;
  for (size_t k = i; k < e; k++) depth += s[k] == '(' ? 1 : s[k] == ')' ? -1 : 0;
  while (e < s.size() && !path_stop(s[e])) {
    if (s[e] == '(') depth++;
    if (s[e] == ')' && depth-- <= 0) break;
    e++;
  }
  return e;
}

static size_t trim_path(const std::string &s, size_t from, size_t e) {
  while (e > from && strchr(".:!,", s[e - 1])) e--;
  return e;
}

// Where the path that starts at `i` ends. A space belongs to it when the name with that space is on disk.
static size_t path_end(const std::string &s, size_t i, size_t from, const std::string &base = "") {
  char q = i > 0 ? s[i - 1] : 0;
  if (q == '"' || q == '\'' || q == '`') {
    size_t e = s.find(q, from), nl = s.find('\n', from);
    if (e != std::string::npos && (nl == std::string::npos || e < nl)) return e;
  }
  size_t e = path_word(s, i, from);
  for (int tries = 0; tries < 6 && e + 1 < s.size() && s[e] == ' ' && !path_stop(s[e + 1]); tries++) {
    size_t f = path_word(s, i, e + 1);
    if (f == e + 1) break;
    // Look a few words ahead for a name that exists.
    size_t g = f;
    bool found = false;
    for (int k = 0; k < 3 && !found; k++) {
      std::string more = s.substr(i, trim_path(s, from, g) - i);
      size_t cut = more.find_first_of("/\\", e - i);
      std::string head = cut == std::string::npos ? more : more.substr(0, cut);
      if (present(native(base.empty() ? head : base + head.substr(1)))) found = true;
      else if (cut != std::string::npos || g + 1 >= s.size() || s[g] != ' ' || path_stop(s[g + 1])) break;
      else g = path_word(s, i, g + 1);
    }
    if (!found && s[i] != '/' && s.substr(e + 1, f - e - 1).find('\\') != std::string::npos && !drive_at(s, e + 1)) found = true, g = f;
    if (!found) break;
    e = g;
  }
  return trim_path(s, from, e);
}

std::string dan_show_paths(const std::string &text) {
  if (text.find('/') == std::string::npos) return text;
  std::string out;
  out.reserve(text.size() + 16);
  for (size_t i = 0; i < text.size();) {
    if (text[i] != '/' || i + 1 >= text.size() || text[i + 1] == '/' || !path_start(text, i)) {
      out += text[i++];
      continue;
    }
    size_t from = 0;
    if (drive_at(text, i + 1) && (i + 3 == text.size() || text[i + 3] == '/' || path_stop(text[i + 3]) || text[i + 3] == ')')) {
      from = i + 3;
    } else {
      for (auto &n : top_dirs()) {
        size_t after = i + 1 + n.size();
        if (after > text.size()) continue;
        size_t k = 0;
        while (k < n.size() && tolower((unsigned char)text[i + 1 + k]) == (unsigned char)n[k]) k++;
        if (k < n.size()) continue;
        if (after < text.size() && text[after] == '/') from = after;
        else if ((after == text.size() || path_stop(text[after]) || strchr(").:,!", text[after])) &&
                 !strstr(kCommands, (" " + n + " ").c_str()))
          from = after;  // A lone /Users, but not a command such as /tools.
        if (from) break;
      }
    }
    std::wstring w;
    size_t e = from ? path_end(text, i, from) : 0;
    if (!from || !to_native(text.substr(i, e - i), w)) {
      out += text[i++];
      continue;
    }
    out += utf8(w);
    i = e;
  }
  return out;
}

std::string dan_read_paths(const std::string &text) {
  if (text.find(':') == std::string::npos && text.find('\\') == std::string::npos) return text;
  std::string out;
  out.reserve(text.size());
  for (size_t i = 0; i < text.size();) {
    bool drive = drive_at(text, i) && i + 2 < text.size() && (text[i + 2] == '\\' || text[i + 2] == '/');
    bool home = text[i] == '~' && i + 1 < text.size() && text[i + 1] == '\\';
    if ((!drive && !home) || !path_start(text, i)) {
      out += text[i++];
      continue;
    }
    size_t e = path_end(text, i, i + 2, home ? home_dir() : "");
    out += dan_user_path(text.substr(i, e - i));
    i = e;
  }
  return out;
}

// ---------- files ----------

static bool is_link_info(DWORD attrs, DWORD tag) {
  return (attrs & FILE_ATTRIBUTE_REPARSE_POINT) && IsReparseTagNameSurrogate(tag);
}

static bool is_link(const std::wstring &w) {
  WIN32_FIND_DATAW f;
  HANDLE h = FindFirstFileW(w.c_str(), &f);
  if (h == INVALID_HANDLE_VALUE) return false;
  FindClose(h);
  return is_link_info(f.dwFileAttributes, f.dwReserved0);
}

static bool present(const std::wstring &w) { return !w.empty() && GetFileAttributesW(w.c_str()) != INVALID_FILE_ATTRIBUTES; }

// Known engine binaries are looked up without their .exe suffix.
static std::wstring exe_alias(const std::string &p) {
  std::wstring w = native(p);
  if (w.empty() || present(w)) return w;
  std::string base = lower(p.substr(p.rfind('/') + 1));
  if (base == "sd-cli" || base == "sd-server" || base == "audiocpp_cli" || base == "audiocpp_server" || base == "audiocpp_gguf")
    if (present(w + L".exe")) return w + L".exe";
  return w;
}

struct dan_stat {
  unsigned long long st_dev, st_ino;
  unsigned st_mode, st_nlink;
  long long st_size;
  struct timespec st_mtim;
  time_t st_mtime;
};

static void fill_stat(HANDLE h, struct dan_stat *s, bool link) {
  BY_HANDLE_FILE_INFORMATION i{};
  GetFileInformationByHandle(h, &i);
  memset(s, 0, sizeof *s);
  s->st_dev = i.dwVolumeSerialNumber;
  s->st_ino = ((unsigned long long)i.nFileIndexHigh << 32) | i.nFileIndexLow;
  s->st_nlink = i.nNumberOfLinks;
  s->st_size = (long long)(((unsigned long long)i.nFileSizeHigh << 32) | i.nFileSizeLow);
  unsigned type = link ? 0120000 : (i.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) ? 0040000 : 0100000;
  unsigned perm = (i.dwFileAttributes & FILE_ATTRIBUTE_READONLY) ? 0555 : 0755;
  s->st_mode = type | perm;
  unsigned long long t = ((unsigned long long)i.ftLastWriteTime.dwHighDateTime << 32) | i.ftLastWriteTime.dwLowDateTime;
  t = t > 116444736000000000ULL ? t - 116444736000000000ULL : 0;
  s->st_mtim.tv_sec = (time_t)(t / 10000000);
  s->st_mtim.tv_nsec = (long)(t % 10000000) * 100;
  s->st_mtime = s->st_mtim.tv_sec;
}

static int do_stat(const char *p, struct dan_stat *s, bool follow) {
  std::string path = p;
  if (!helper_name(path).empty()) {
    memset(s, 0, sizeof *s);
    s->st_mode = 0100755, s->st_nlink = 1;
    return 0;
  }
  std::wstring w = exe_alias(path);
  if (w.empty()) return enoent();
  DWORD a = GetFileAttributesW(w.c_str());
  if (a == INVALID_FILE_ATTRIBUTES) return fail();
  bool link = !follow && (a & FILE_ATTRIBUTE_REPARSE_POINT) && is_link(w);
  HANDLE h = CreateFileW(w.c_str(), FILE_READ_ATTRIBUTES, FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE, nullptr,
                         OPEN_EXISTING, FILE_FLAG_BACKUP_SEMANTICS | (link ? FILE_FLAG_OPEN_REPARSE_POINT : 0), nullptr);
  if (h == INVALID_HANDLE_VALUE) return fail();
  fill_stat(h, s, link);
  CloseHandle(h);
  return 0;
}

int dan_stat(const char *p, struct dan_stat *s) { return do_stat(p, s, true); }
int lstat(const char *p, struct dan_stat *s) { return do_stat(p, s, false); }
int dan_fstat(int fd, struct dan_stat *s) {
  HANDLE h = (HANDLE)_get_osfhandle(fd);
  if (h == INVALID_HANDLE_VALUE) return errno = EBADF, -1;
  fill_stat(h, s, false);
  if (GetFileType(h) != FILE_TYPE_DISK) s->st_mode = 0020000;
  return 0;
}

std::string dan_true_case(const std::string &p) {
  if (p.size() < 2 || p[0] != '/') return p;
  std::string o;
  size_t b = 1;
  if (drive_prefix(p)) {
    o = std::string("/") + (char)toupper((unsigned char)p[1]) + ":";
    if (o[1] == (char)root_drive()) o.clear();
    b = 4;
  }
  bool missing = false;
  while (b <= p.size()) {
    size_t e = p.find('/', b);
    if (e == std::string::npos) e = p.size();
    std::string c = p.substr(b, e - b);
    b = e + 1;
    if (c.empty()) continue;
    if (!missing) {
      std::wstring w = native(o + "/" + c);
      WIN32_FIND_DATAW f;
      HANDLE h = w.empty() ? INVALID_HANDLE_VALUE : FindFirstFileW(w.c_str(), &f);
      if (h == INVALID_HANDLE_VALUE) missing = true;
      else FindClose(h), c = utf8(f.cFileName);
    }
    o += "/" + c;
  }
  return o.empty() ? "/" : o;
}

int dan_access(const char *p, int mode) {
  std::string path = p;
  if (!helper_name(path).empty()) return 0;
  if (path.compare(0, 9, "/dev/dan/") == 0) return browser_exe(path.substr(9)).empty() ? enoent() : 0;
  bool found;
  virtual_file(path, found);
  if (found) return 0;
  std::wstring w = native(path);
  if (w.empty()) return enoent();
  DWORD a = GetFileAttributesW(w.c_str());
  if (mode & 1) {
    if (a == INVALID_FILE_ATTRIBUTES) {
      w += L".exe";
      a = GetFileAttributesW(w.c_str());
      if (a == INVALID_FILE_ATTRIBUTES) return enoent();
    }
    std::string l = lower(utf8(w));
    // Windows' timeout.exe only waits.
    if (l.size() > 21 && l.compare(l.size() - 21, 21, "\\system32\\timeout.exe") == 0) return enoent();
    if ((a & FILE_ATTRIBUTE_DIRECTORY) || l.size() < 4 || l.compare(l.size() - 4, 4, ".exe") != 0) return errno = EACCES, -1;
    return 0;
  }
  if (a == INVALID_FILE_ATTRIBUTES) return fail();
  if ((mode & 2) && (a & FILE_ATTRIBUTE_READONLY) && !(a & FILE_ATTRIBUTE_DIRECTORY)) return errno = EACCES, -1;
  return 0;
}

int dan_mkdir(const char *p, int) {
  std::wstring w = native(p);
  if (w.empty()) return enoent();
  return CreateDirectoryW(w.c_str(), nullptr) ? 0 : fail();
}

int dan_chmod(const char *p, int mode) {
  std::wstring w = exe_alias(p);
  DWORD a = w.empty() ? INVALID_FILE_ATTRIBUTES : GetFileAttributesW(w.c_str());
  if (a == INVALID_FILE_ATTRIBUTES) return enoent();
  DWORD n = (mode & 0200) ? a & ~FILE_ATTRIBUTE_READONLY : a | FILE_ATTRIBUTE_READONLY;
  if (n != a && !(a & FILE_ATTRIBUTE_DIRECTORY)) SetFileAttributesW(w.c_str(), n);
  return 0;
}

static int remove_path(const std::wstring &w) {
  DWORD a = GetFileAttributesW(w.c_str());
  if (a == INVALID_FILE_ATTRIBUTES) return fail();
  if (a & FILE_ATTRIBUTE_DIRECTORY) return RemoveDirectoryW(w.c_str()) ? 0 : fail();
  if (a & FILE_ATTRIBUTE_READONLY) SetFileAttributesW(w.c_str(), a & ~FILE_ATTRIBUTE_READONLY);
  // Unlink the name at once even while the file is still open, as on Unix.
  HANDLE h = CreateFileW(w.c_str(), DELETE, FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE, nullptr, OPEN_EXISTING,
                         FILE_FLAG_OPEN_REPARSE_POINT, nullptr);
  if (h != INVALID_HANDLE_VALUE) {
    FILE_DISPOSITION_INFO_EX d{FILE_DISPOSITION_FLAG_DELETE | FILE_DISPOSITION_FLAG_POSIX_SEMANTICS};
    BOOL ok = SetFileInformationByHandle(h, FileDispositionInfoEx, &d, sizeof d);
    CloseHandle(h);
    if (ok) return 0;
  }
  return DeleteFileW(w.c_str()) ? 0 : fail();
}

int dan_unlink(const char *p) {
  std::wstring w = native(p);
  if (w.empty()) return enoent();
  DWORD a = GetFileAttributesW(w.c_str());
  if (a != INVALID_FILE_ATTRIBUTES && (a & FILE_ATTRIBUTE_DIRECTORY) && !is_link(w)) return errno = EISDIR, -1;
  return remove_path(w);
}

int dan_chdir(const char *p) {
  std::wstring w = native(p);
  return !w.empty() && SetCurrentDirectoryW(w.c_str()) ? 0 : fail();
}

static int move_path(const std::wstring &a, const std::wstring &b) {
  if (MoveFileExW(a.c_str(), b.c_str(), MOVEFILE_REPLACE_EXISTING)) return 0;
  DWORD e = GetLastError();
  if (e == ERROR_ACCESS_DENIED || e == ERROR_SHARING_VIOLATION) {
    // Replace a target that is still open for reading.
    std::wstring full(32768, 0);
    DWORD n = GetFullPathNameW(b.c_str(), (DWORD)full.size(), &full[0], nullptr);
    HANDLE h = CreateFileW(a.c_str(), DELETE | SYNCHRONIZE, FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE, nullptr,
                           OPEN_EXISTING, FILE_FLAG_BACKUP_SEMANTICS | FILE_FLAG_OPEN_REPARSE_POINT, nullptr);
    if (h != INVALID_HANDLE_VALUE) {
      bool ok = false;
      if (n && n < full.size()) {
        std::vector<char> buf(sizeof(FILE_RENAME_INFO) + n * sizeof(wchar_t));
        auto *ri = (FILE_RENAME_INFO *)buf.data();
        ri->Flags = FILE_RENAME_FLAG_REPLACE_IF_EXISTS | FILE_RENAME_FLAG_POSIX_SEMANTICS;
        ri->FileNameLength = n * sizeof(wchar_t);
        memcpy(ri->FileName, full.data(), ri->FileNameLength);
        ok = SetFileInformationByHandle(h, FileRenameInfoEx, ri, (DWORD)buf.size());
      }
      CloseHandle(h);
      if (ok) return 0;
    }
  }
  // A running executable cannot be overwritten, but it can be moved aside.
  if ((e == ERROR_ACCESS_DENIED || e == ERROR_SHARING_VIOLATION) && present(b) && b.size() > 4 &&
      _wcsicmp(b.c_str() + b.size() - 4, L".exe") == 0) {
    std::wstring old = b + L".old";
    DeleteFileW(old.c_str());
    if (MoveFileExW(b.c_str(), old.c_str(), 0)) {
      if (MoveFileExW(a.c_str(), b.c_str(), 0)) return 0;
      MoveFileExW(old.c_str(), b.c_str(), 0);
    }
  }
  set_errno(e);
  return -1;
}

static std::wstring final_path(const std::wstring &w) {
  HANDLE h = CreateFileW(w.c_str(), FILE_READ_ATTRIBUTES, FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE, nullptr,
                         OPEN_EXISTING, FILE_FLAG_BACKUP_SEMANTICS, nullptr);
  if (h == INVALID_HANDLE_VALUE) return L"";
  std::wstring b(32768, 0);
  DWORD n = GetFinalPathNameByHandleW(h, &b[0], (DWORD)b.size(), FILE_NAME_NORMALIZED);
  CloseHandle(h);
  if (!n || n >= b.size()) return L"";
  b.resize(n);
  return b;
}

char *realpath(const char *p, char *out) {
  std::wstring w = native(p);
  std::wstring f = w.empty() ? L"" : final_path(w);
  if (f.empty()) return errno = ENOENT, nullptr;
  std::string u = to_unix(f);
  if (out) return strcpy(out, u.c_str());
  return _strdup(u.c_str());
}

ssize_t readlink(const char *p, char *buf, size_t n) {
  std::string path = p, r;
  if (path == "/proc/self/exe") r = self_path();
  else if (path.compare(0, 6, "/proc/") == 0 && path.size() > 10 && path.compare(path.size() - 4, 4, "/exe") == 0) {
    DWORD pid = (DWORD)atoi(path.c_str() + 6);
    HANDLE h = OpenProcess(PROCESS_QUERY_LIMITED_INFORMATION, FALSE, pid);
    if (!h) return enoent();
    std::wstring b(32768, 0);
    DWORD len = (DWORD)b.size();
    BOOL ok = QueryFullProcessImageNameW(h, 0, &b[0], &len);
    CloseHandle(h);
    if (!ok) return enoent();
    b.resize(len);
    r = to_unix(b);
  } else return errno = EINVAL, -1;
  size_t k = std::min(n, r.size());
  memcpy(buf, r.data(), k);
  return (ssize_t)k;
}

// ---------- CRT replacements ----------

static FILE *memory_file(const std::string &data) {
  wchar_t dir[MAX_PATH + 1], name[MAX_PATH + 1];
  if (!GetTempPathW(MAX_PATH, dir) || !GetTempFileNameW(dir, L"dan", 0, name)) return nullptr;
  HANDLE h = CreateFileW(name, GENERIC_READ | GENERIC_WRITE, FILE_SHARE_READ | FILE_SHARE_DELETE, nullptr, CREATE_ALWAYS,
                         FILE_ATTRIBUTE_TEMPORARY | FILE_FLAG_DELETE_ON_CLOSE, nullptr);
  if (h == INVALID_HANDLE_VALUE) return nullptr;
  DWORD n;
  WriteFile(h, data.data(), (DWORD)data.size(), &n, nullptr);
  SetFilePointer(h, 0, nullptr, FILE_BEGIN);
  int fd = _open_osfhandle((intptr_t)h, _O_RDONLY | _O_BINARY);
  return _fdopen(fd, "rb");
}

static std::wstring binary_mode(const wchar_t *m) {
  std::wstring s = m;
  if (s.find_first_of(L"bt") == std::wstring::npos && s.find(L',') == std::wstring::npos) s += L'b';
  return s;
}

extern "C" {
// Opens with delete sharing so files can be removed or replaced while open.
static FILE *__real__wfopen(const wchar_t *n, const wchar_t *m) {
  if (!m[0] || wcschr(m, L',') || wcschr(m, L't') || wcschr(m, L'x')) return _wfsopen(n, m, 0x40);
  bool plus = wcschr(m, L'+') != nullptr;
  DWORD want = GENERIC_READ, how = OPEN_EXISTING;
  int fl = _O_RDONLY;
  if (m[0] == L'w') want = GENERIC_WRITE, how = CREATE_ALWAYS, fl = _O_WRONLY;
  else if (m[0] == L'a') want = FILE_APPEND_DATA | SYNCHRONIZE, how = OPEN_ALWAYS, fl = _O_WRONLY | _O_APPEND;
  else if (m[0] != L'r') return _wfsopen(n, m, 0x40);
  if (plus) {
    want |= GENERIC_READ | (m[0] == L'a' ? 0 : GENERIC_WRITE);
    fl = (fl & _O_APPEND) | _O_RDWR;
  }
  HANDLE h = CreateFileW(n, want, FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE, nullptr, how, FILE_ATTRIBUTE_NORMAL, nullptr);
  if (h == INVALID_HANDLE_VALUE) return fail(), nullptr;
  int fd = _open_osfhandle((intptr_t)h, fl | _O_BINARY | _O_NOINHERIT);
  if (fd < 0) return CloseHandle(h), nullptr;
  FILE *f = _wfdopen(fd, m);
  if (!f) _close(fd);
  return f;
}

int __wrap__wopen(const wchar_t *name, int flags, int mode) {
  if (name[0] != L'/') return _wsopen(name, flags, 0x40, mode);
  std::wstring w = native(utf8(name));
  if (w.empty()) return enoent();
  return _wsopen(w.c_str(), flags, 0x40, mode);
}
void *__wrap___imp__wopen = (void *)__wrap__wopen;

FILE *__wrap__wfopen(const wchar_t *name, const wchar_t *mode) {
  std::wstring m = binary_mode(mode);
  if (name[0] != L'/') return __real__wfopen(name, m.c_str());
  std::string p = utf8(name);
  bool found;
  std::string v = virtual_file(p, found);
  if (found) return memory_file(v);
  std::wstring w = native(p);
  if (w.empty()) return errno = ENOENT, nullptr;
  return __real__wfopen(w.c_str(), m.c_str());
}

void *__wrap___imp__wfopen = (void *)__wrap__wfopen;

FILE *__wrap_fopen(const char *name, const char *mode) {
  std::string p = name;
  bool found;
  std::string v = virtual_file(p, found);
  if (found) return memory_file(v);
  std::wstring w = native(p);
  if (w.empty()) return errno = ENOENT, nullptr;
  return __real__wfopen(w.c_str(), binary_mode(wide(mode).c_str()).c_str());
}

int __wrap_rename(const char *a, const char *b) {
  std::wstring x = native(a), y = native(b);
  if (x.empty() || y.empty()) return enoent();
  return move_path(x, y);
}

int __wrap_remove(const char *p) {
  std::wstring w = native(p);
  return w.empty() ? enoent() : remove_path(w);
}

int __wrap_open(const char *p, int flags, ...) {
  std::wstring w = native(p);
  if (w.empty()) return enoent();
  if ((flags & 0x2000000) && is_link(w)) return errno = ELOOP, -1;
  int acc = flags & _O_ACCMODE;
  DWORD want = acc == _O_RDONLY ? GENERIC_READ : acc == _O_WRONLY ? GENERIC_WRITE : GENERIC_READ | GENERIC_WRITE;
  if (flags & _O_APPEND) want = (want & ~GENERIC_WRITE) | FILE_APPEND_DATA | SYNCHRONIZE;
  DWORD how = OPEN_EXISTING;
  if ((flags & _O_CREAT) && (flags & _O_EXCL)) how = CREATE_NEW;
  else if ((flags & _O_CREAT) && (flags & _O_TRUNC)) how = CREATE_ALWAYS;
  else if (flags & _O_CREAT) how = OPEN_ALWAYS;
  else if (flags & _O_TRUNC) how = TRUNCATE_EXISTING;
  HANDLE h = CreateFileW(w.c_str(), want, FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE, nullptr, how,
                         FILE_ATTRIBUTE_NORMAL | (acc == _O_RDONLY ? FILE_FLAG_BACKUP_SEMANTICS : 0), nullptr);
  if (h == INVALID_HANDLE_VALUE) return fail();
  int fd = _open_osfhandle((intptr_t)h, (flags & (_O_ACCMODE | _O_APPEND)) | _O_BINARY | _O_NOINHERIT);
  if (fd < 0) CloseHandle(h);
  return fd;
}

int __wrap_read(int fd, void *buf, unsigned n) {
  if (fd >= kSockBase) return ::recv(sock_of(fd), (char *)buf, (int)n, 0);
  return _read(fd, buf, n);
}

int __wrap_write(int fd, const void *buf, unsigned n) {
  if (fd >= kSockBase) return ::send(sock_of(fd), (const char *)buf, (int)n, 0);
  return _write(fd, buf, n);
}

int __wrap_close(int fd) {
  if (fd >= kSockBase) return close_sock(fd) ? 0 : (errno = EBADF, -1);
  return _close(fd);
}
}

ssize_t pread(int fd, void *buf, size_t n, long long at) {
  OVERLAPPED o{};
  o.Offset = (DWORD)at, o.OffsetHigh = (DWORD)(at >> 32);
  DWORD got = 0;
  if (!ReadFile((HANDLE)_get_osfhandle(fd), buf, (DWORD)n, &got, &o)) return GetLastError() == ERROR_HANDLE_EOF ? 0 : fail();
  return got;
}

ssize_t pwrite(int fd, const void *buf, size_t n, long long at) {
  OVERLAPPED o{};
  o.Offset = (DWORD)at, o.OffsetHigh = (DWORD)(at >> 32);
  DWORD put = 0;
  if (!WriteFile((HANDLE)_get_osfhandle(fd), buf, (DWORD)n, &put, &o)) return fail();
  return put;
}

int pipe2(int fd[2], int) { return _pipe(fd, 65536, _O_BINARY | _O_NOINHERIT); }

int flock(int fd, int) {
  OVERLAPPED o{};
  o.OffsetHigh = 0x7fffffff;  // lock past the end so others can still read the file
  return LockFileEx((HANDLE)_get_osfhandle(fd), LOCKFILE_EXCLUSIVE_LOCK | LOCKFILE_FAIL_IMMEDIATELY, 0, 1, 0, &o) ? 0 : fail();
}

struct dan_pollfd {
  int fd;
  short events, revents;
};

static bool ready(const dan_pollfd &p) {
  if (p.fd < 0) return false;
  if (p.fd == kDisplayFd) return wait_display(0);
  if (p.fd >= kSockBase) return sock_ready(p.fd, (p.events & 4) != 0);
  HANDLE h = (HANDLE)_get_osfhandle(p.fd);
  if (h == INVALID_HANDLE_VALUE) return true;
  if (GetFileType(h) != FILE_TYPE_PIPE) return true;
  DWORD avail = 0;
  if (!PeekNamedPipe(h, nullptr, 0, nullptr, &avail, nullptr)) return true;
  return avail > 0;
}

extern "C" int dan_poll(struct dan_pollfd *fds, unsigned long long n, int ms) {
  ULONGLONG end = GetTickCount64() + (ms < 0 ? 0 : ms);
  bool display = false;
  for (unsigned long long i = 0; i < n; i++) display |= fds[i].fd == kDisplayFd;
  for (;;) {
    int hits = 0;
    for (unsigned long long i = 0; i < n; i++) {
      fds[i].revents = ready(fds[i]) ? fds[i].events : 0;
      hits += fds[i].revents != 0;
    }
    if (hits) return hits;
    ULONGLONG now = GetTickCount64();
    if (ms >= 0 && now >= end) return 0;
    int left = ms < 0 ? 10 : (int)std::min<ULONGLONG>(end - now, n == 1 && display ? 1000 : 5);
    if (display) wait_display(left);
    else Sleep(left);
  }
}

ssize_t getrandom(void *buf, size_t n, unsigned) {
  if (BCryptGenRandom(nullptr, (PUCHAR)buf, (ULONG)n, BCRYPT_USE_SYSTEM_PREFERRED_RNG) != 0) return errno = EIO, -1;
  return (ssize_t)n;
}

struct tm *localtime_r(const time_t *t, struct tm *out) { return localtime_s(out, t) == 0 ? out : nullptr; }

struct statvfs {
  unsigned long long f_bavail, f_frsize;
};
int statvfs(const char *p, struct statvfs *v) {
  ULARGE_INTEGER avail;
  std::wstring w = native(p);
  if (w.empty() || !GetDiskFreeSpaceExW(w.c_str(), &avail, nullptr, nullptr)) return fail();
  v->f_bavail = avail.QuadPart, v->f_frsize = 1;
  return 0;
}

FILE *dan_popen(const char *cmd, const char *) {
  if (strncmp(cmd, "fc-match", 8) == 0) return memory_file(font_match("monospace:bold"));
  return errno = ENOENT, nullptr;
}
int dan_pclose(FILE *f) { return fclose(f); }

void *dlopen(const char *name, int) {
  if (!strcmp(name, "libz.so.1")) return (void *)1;
  if (!strcmp(name, "libXtst.so.6")) return (void *)2;
  return nullptr;
}
void *dlsym(void *lib, const char *name) {
  if (lib == (void *)1) return zlib_symbol(name);
  if (lib == (void *)2) return xtest_symbol(name);
  return nullptr;
}

// ---------- std::filesystem ----------

namespace std {
namespace danfs {


path path::parent_path() const {
  size_t e = s_.size();
  while (e > 1 && s_[e - 1] == '/') e--;
  size_t k = s_.rfind('/', e ? e - 1 : 0);
  if (k == std::string::npos || s_.empty()) return path();
  if (k == 0) return path("/");
  return path(s_.substr(0, k));
}
path path::filename() const {
  size_t k = s_.rfind('/');
  return path(k == std::string::npos ? s_ : s_.substr(k + 1));
}
path path::extension() const {
  std::string f = filename().s_;
  size_t d = f.rfind('.');
  if (d == std::string::npos || d == 0 || f == "..") return path();
  return path(f.substr(d));
}
path path::stem() const {
  std::string f = filename().s_;
  return path(f.substr(0, f.size() - extension().s_.size()));
}
path path::lexically_normal() const {
  bool abs = !s_.empty() && s_[0] == '/';
  vector<std::string> parts;
  for (size_t b = 0; b <= s_.size();) {
    size_t e = s_.find('/', b);
    if (e == std::string::npos) e = s_.size();
    std::string c = s_.substr(b, e - b);
    b = e + 1;
    if (c.empty() || c == ".") continue;
    if (c == "..") {
      if (!parts.empty() && parts.back() != "..") parts.pop_back();
      else if (!abs) parts.push_back(c);
      continue;
    }
    parts.push_back(c);
  }
  std::string o = abs ? "/" : "";
  for (size_t i = 0; i < parts.size(); i++) o += (i ? "/" : "") + parts[i];
  if (o.empty()) return path(".");
  return path(o);
}

static void err(error_code &ec) {
  set_errno(GetLastError());
  ec = error_code(errno, generic_category());
}
static bool resolve(const path &p, wstring &w, error_code &ec) {
  ec.clear();
  if (to_native(p.string(), w)) return true;
  ec = error_code(ENOENT, generic_category());
  return false;
}
static DWORD attrs(const path &p, error_code &ec) {
  wstring w;
  if (!resolve(p, w, ec)) return INVALID_FILE_ATTRIBUTES;
  DWORD a = GetFileAttributesW(w.c_str());
  if (a == INVALID_FILE_ATTRIBUTES) err(ec);
  return a;
}

file_status symlink_status(const path &p, error_code &ec) {
  DWORD a = attrs(p, ec);
  file_status s;
  if (a != INVALID_FILE_ATTRIBUTES) s.kind = 1;
  return s;
}
bool exists(const path &p, error_code &ec) {
  if (!helper_name(p.string()).empty()) return ec.clear(), true;
  bool r = attrs(p, ec) != INVALID_FILE_ATTRIBUTES;
  if (!r && ec.value() == ENOENT) ec.clear();
  return r;
}
bool is_directory(const path &p, error_code &ec) {
  DWORD a = attrs(p, ec);
  return a != INVALID_FILE_ATTRIBUTES && (a & FILE_ATTRIBUTE_DIRECTORY);
}
bool is_regular_file(const path &p, error_code &ec) {
  if (!helper_name(p.string()).empty()) return ec.clear(), true;
  wstring w = exe_alias(p.string());
  ec.clear();
  DWORD a = w.empty() ? INVALID_FILE_ATTRIBUTES : GetFileAttributesW(w.c_str());
  if (a == INVALID_FILE_ATTRIBUTES) return ec = error_code(ENOENT, generic_category()), false;
  return !(a & (FILE_ATTRIBUTE_DIRECTORY | FILE_ATTRIBUTE_DEVICE));
}
bool is_symlink(const path &p, error_code &ec) {
  DWORD a = attrs(p, ec);
  return a != INVALID_FILE_ATTRIBUTES && (a & FILE_ATTRIBUTE_REPARSE_POINT) && is_link(native(p.string()));
}
bool equivalent(const path &a, const path &b, error_code &ec) {
  struct dan_stat x, y;
  ec.clear();
  if (dan_stat(a.c_str(), &x) || dan_stat(b.c_str(), &y)) return ec = error_code(errno, generic_category()), false;
  return x.st_dev == y.st_dev && x.st_ino == y.st_ino;
}
uintmax_t file_size(const path &p, error_code &ec) {
  struct dan_stat s;
  ec.clear();
  if (dan_stat(p.c_str(), &s)) return ec = error_code(errno, generic_category()), (uintmax_t)-1;
  return (uintmax_t)s.st_size;
}

vector<string> list_dir(const string &dir, error_code &ec) {
  vector<string> v;
  wstring w;
  if (!resolve(dir, w, ec)) return v;
  DWORD a = GetFileAttributesW(w.c_str());
  if (a == INVALID_FILE_ATTRIBUTES) return err(ec), v;
  if (!(a & FILE_ATTRIBUTE_DIRECTORY)) return ec = error_code(ENOTDIR, generic_category()), v;
  WIN32_FIND_DATAW f;
  HANDLE h = FindFirstFileExW((w + L"\\*").c_str(), FindExInfoBasic, &f, FindExSearchNameMatch, nullptr, FIND_FIRST_EX_LARGE_FETCH);
  if (h == INVALID_HANDLE_VALUE) {
    if (GetLastError() != ERROR_FILE_NOT_FOUND) err(ec);
    return v;
  }
  do {
    if (!wcscmp(f.cFileName, L".") || !wcscmp(f.cFileName, L"..")) continue;
    v.push_back(utf8(f.cFileName));
  } while (FindNextFileW(h, &f));
  FindClose(h);
  return v;
}

bool is_empty(const path &p, error_code &ec) {
  if (is_directory(p, ec)) return list_dir(p.string(), ec).empty();
  return file_size(p, ec) == 0;
}

bool create_directories(const path &p, error_code &ec) {
  wstring w;
  if (!resolve(p, w, ec)) return false;
  DWORD a = GetFileAttributesW(w.c_str());
  if (a != INVALID_FILE_ATTRIBUTES) {
    if (!(a & FILE_ATTRIBUTE_DIRECTORY)) ec = error_code(ENOTDIR, generic_category());
    return false;
  }
  for (size_t i = w.size() > 2 && w[1] == L':' ? 3 : 1; i <= w.size(); i++) {
    if (i < w.size() && w[i] != L'\\') continue;
    wstring part = w.substr(0, i);
    if (part.empty() || part.back() == L':') continue;
    if (!CreateDirectoryW(part.c_str(), nullptr) && GetLastError() != ERROR_ALREADY_EXISTS) return err(ec), false;
  }
  return true;
}

bool remove(const path &p, error_code &ec) {
  ec.clear();
  wstring w = exe_alias(p.string());
  if (w.empty()) return false;
  if (!present(w)) return false;
  if (remove_path(w)) return ec = error_code(errno, generic_category()), false;
  return true;
}
bool remove(const path &p) {
  error_code ec;
  return remove(p, ec);
}

static uintmax_t rm_tree(const wstring &w, error_code &ec) {
  DWORD a = GetFileAttributesW(w.c_str());
  if (a == INVALID_FILE_ATTRIBUTES) return 0;
  uintmax_t n = 0;
  if ((a & FILE_ATTRIBUTE_DIRECTORY) && !is_link(w)) {
    WIN32_FIND_DATAW f;
    HANDLE h = FindFirstFileW((w + L"\\*").c_str(), &f);
    if (h != INVALID_HANDLE_VALUE) {
      do {
        if (wcscmp(f.cFileName, L".") && wcscmp(f.cFileName, L"..")) n += rm_tree(w + L"\\" + f.cFileName, ec);
      } while (FindNextFileW(h, &f));
      FindClose(h);
    }
  }
  if (remove_path(w)) return ec = error_code(errno, generic_category()), n;
  return n + 1;
}

uintmax_t remove_all(const path &p, error_code &ec) {
  ec.clear();
  wstring w = exe_alias(p.string());
  return w.empty() ? 0 : rm_tree(w, ec);
}

void rename(const path &a, const path &b, error_code &ec) {
  wstring x, y;
  if (!resolve(a, x, ec) || !resolve(b, y, ec)) return;
  if (move_path(x, y)) ec = error_code(errno, generic_category());
}

bool copy_file(const path &a, const path &b, copy_options o, error_code &ec) {
  wstring x, y;
  if (!resolve(a, x, ec) || !resolve(b, y, ec)) return false;
  bool over = (int)o & (int)copy_options::overwrite_existing;
  if (!CopyFileW(x.c_str(), y.c_str(), !over)) return err(ec), false;
  return true;
}

static void copy_tree(const wstring &a, const wstring &b, bool rec, error_code &ec) {
  DWORD at = GetFileAttributesW(a.c_str());
  if (at == INVALID_FILE_ATTRIBUTES) return err(ec);
  if (is_link(a)) return (void)(ec = error_code(ENOTSUP, generic_category()));
  if (!(at & FILE_ATTRIBUTE_DIRECTORY)) {
    if (!CopyFileW(a.c_str(), b.c_str(), TRUE)) err(ec);
    return;
  }
  if (!CreateDirectoryW(b.c_str(), nullptr) && GetLastError() != ERROR_ALREADY_EXISTS) return err(ec);
  if (!rec) return;
  WIN32_FIND_DATAW f;
  HANDLE h = FindFirstFileW((a + L"\\*").c_str(), &f);
  if (h == INVALID_HANDLE_VALUE) return;
  do {
    if (wcscmp(f.cFileName, L".") && wcscmp(f.cFileName, L"..")) copy_tree(a + L"\\" + f.cFileName, b + L"\\" + f.cFileName, rec, ec);
  } while (!ec && FindNextFileW(h, &f));
  FindClose(h);
}

void copy(const path &a, const path &b, copy_options o, error_code &ec) {
  wstring x, y;
  if (!resolve(a, x, ec) || !resolve(b, y, ec)) return;
  copy_tree(x, y, (int)o & (int)copy_options::recursive, ec);
}

void create_hard_link(const path &a, const path &b, error_code &ec) {
  wstring x, y;
  if (!resolve(a, x, ec) || !resolve(b, y, ec)) return;
  if (!CreateHardLinkW(y.c_str(), x.c_str(), nullptr)) err(ec);
}

void create_symlink(const path &a, const path &b, error_code &ec) {
  wstring x, y;
  if (!resolve(a, x, ec) || !resolve(b, y, ec)) return;
  if (!CreateSymbolicLinkW(y.c_str(), x.c_str(), SYMBOLIC_LINK_FLAG_ALLOW_UNPRIVILEGED_CREATE)) err(ec);
}

path read_symlink(const path &p, error_code &ec) {
  wstring w;
  if (!resolve(p, w, ec)) return path();
  wstring f = final_path(w);
  if (f.empty()) return err(ec), path();
  return path(to_unix(f));
}

path absolute(const path &p, error_code &ec) {
  ec.clear();
  const string &s = p.string();
  if (!s.empty() && s[0] == '/') return p;
  wstring b(32768, 0);
  b.resize(GetCurrentDirectoryW((DWORD)b.size(), &b[0]));
  return path(to_unix(b)) / p;
}

path weakly_canonical(const path &p, error_code &ec) {
  path a = absolute(p, ec).lexically_normal();
  wstring f = final_path(native(a.string()));
  if (!f.empty()) return path(to_unix(f));
  wstring d = final_path(native(a.parent_path().string()));
  return d.empty() ? a : path(to_unix(d)) / a.filename();
}

path relative(const path &p, const path &base, error_code &ec) {
  ec.clear();
  path a = weakly_canonical(p, ec);
  if (ec) return path();
  path b = weakly_canonical(base, ec);
  if (ec) return path();

  auto split = [](const string &s) {
    vector<string> out;
    size_t i = 0;
    while (i < s.size()) {
      while (i < s.size() && s[i] == '/') i++;
      size_t j = i;
      while (j < s.size() && s[j] != '/') j++;
      if (j > i) out.push_back(s.substr(i, j - i));
      i = j;
    }
    return out;
  };

  vector<string> ap = split(a.string()), bp = split(b.string());
  size_t common = 0;
  while (common < ap.size() && common < bp.size() && ap[common] == bp[common]) common++;

  string out;
  for (size_t i = common; i < bp.size(); i++) out += (out.empty() ? "" : "/") + string("..");
  for (size_t i = common; i < ap.size(); i++) out += (out.empty() ? "" : "/") + ap[i];

  return path(out.empty() ? "." : out);
}

directory_iterator::directory_iterator(const path &p, error_code &ec) {
  auto names = list_dir(p.string(), ec);
  if (names.empty()) return;
  v_ = make_shared<vector<directory_entry>>();
  for (auto &n : names) v_->emplace_back(p / path(n));
}

void recursive_directory_iterator::enter(const path &p, error_code &ec) {
  auto names = list_dir(p.string(), ec);
  if (names.empty()) return;
  Level l;
  for (auto &n : names) l.v.emplace_back(p / path(n));
  st_->push_back(std::move(l));
}

recursive_directory_iterator::recursive_directory_iterator(const path &p, directory_options, error_code &ec)
    : st_(make_shared<vector<Level>>()) {
  enter(p, ec);
  if (st_->empty()) st_.reset();
  skip_ = false;
}

recursive_directory_iterator &recursive_directory_iterator::increment(error_code &ec) {
  ec.clear();
  path cur = (*this)->path();
  error_code e2;
  bool down = !skip_ && is_directory(cur, e2) && !is_symlink(cur, e2);
  skip_ = false;
  if (down) {
    size_t before = st_->size();
    enter(cur, e2);
    if (st_->size() > before) return *this;
  }
  while (!st_->empty()) {
    Level &l = st_->back();
    if (++l.i < l.v.size()) return *this;
    st_->pop_back();
  }
  st_.reset();
  return *this;
}

}  // namespace danfs
}  // namespace std
