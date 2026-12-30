#include "prebuilt.h"

#include <cstdio>
#include <cstdlib>
#include <fstream>
#include <sstream>
#if defined(__GLIBC__)
#include <gnu/libc-version.h>
#endif
#if defined(_WIN32) && (defined(__x86_64__) || defined(_M_X64))
#include <cpuid.h>
#endif

using std::string;

static const char *kRepo = "hyperescanorsimp/dannshit";

static bool chars(const string &s, const char *extra, size_t max) {
  if (s.empty() || s.size() > max) return false;
  for (unsigned char c : s)
    if (!((c >= 'a' && c <= 'z') || (c >= '0' && c <= '9') || (c && string(extra).find((char)c) != string::npos)))
      return false;
  return true;
}

static bool hex(const string &s, size_t n) { return s.size() == n && s.find_first_not_of("0123456789abcdef") == string::npos; }

bool release_remote(const string &url) {
  string u = url;
  for (char &c : u)
    if (c >= 'A' && c <= 'Z') c += 'a' - 'A';
  if (!u.empty() && u.back() == '/') u.pop_back();
  if (u.size() > 4 && u.compare(u.size() - 4, 4, ".git") == 0) u.resize(u.size() - 4);
  for (const char *p : {"https://github.com/", "git@github.com:", "ssh://git@github.com/"})
    if (u == string(p) + kRepo) return true;
  // An https remote may carry a user name.
  size_t at = u.find('@');
  return u.rfind("https://", 0) == 0 && at != string::npos && u.find('/', 8) > at &&
         u.substr(at + 1) == string("github.com/") + kRepo;
}

string release_url(const string &commit) { return string("https://github.com/") + kRepo + "/releases/download/dan-" + commit + "/"; }

string release_run_url(const string &commit) {
  return string("https://api.github.com/repos/") + kRepo + "/actions/workflows/release.yml/runs?per_page=1&head_sha=" + commit;
}

int release_running(const string &report) {
  auto value = [&](const string &key) {
    size_t at = report.find("\"" + key + "\":");
    if (at == string::npos) return string();
    at = report.find_first_not_of(" \"", at + key.size() + 3);
    if (at == string::npos) return string();
    return report.substr(at, report.find_first_of("\",\n", at) - at);
  };
  string count = value("total_count");
  if (count.empty() || count.find_first_not_of("0123456789") != string::npos) return -1;
  if (count == "0") return 0;
  string status = value("status");
  if (status.empty()) return -1;
  if (status != "completed") return 1;
  return value("conclusion") == "success" ? 2 : 0;
}

bool release_branch(const string &workflow, const string &branch) {
  size_t at = workflow.find("branches: [");
  if (at == string::npos || branch.empty()) return false;
  at += 11;
  size_t end = workflow.find(']', at);
  if (end == string::npos) return false;
  std::istringstream in(workflow.substr(at, end - at));
  for (string b; std::getline(in, b, ',');) {
    b.erase(0, b.find_first_not_of(' '));
    if (b == branch) return true;
  }
  return false;
}

bool version_at_least(const string &have, const string &need) {
  int a = 0, b = 0, c = 0, d = 0;
  if (std::sscanf(have.c_str(), "%d.%d", &a, &b) != 2 || std::sscanf(need.c_str(), "%d.%d", &c, &d) != 2) return false;
  return a != c ? a > c : b >= d;
}

string glibc_version() {
#if defined(__GLIBC__)
  return gnu_get_libc_version();
#else
  return "";
#endif
}

#if defined(_WIN32) && (defined(__x86_64__) || defined(_M_X64))
// Reads the same feature names Linux shows in /proc/cpuinfo, so the CPU levels in release/cpu-levels.txt apply to both.
string cpu_flags() {
  unsigned a = 0, b = 0, c = 0, d = 0;
  if (!__get_cpuid(1, &a, &b, &c, &d)) return "";
  string f;
  auto add = [&](bool on, const char *name) {
    if (on) f += string(" ") + name;
  };
  add(c & (1u << 0), "pni");
  add(c & (1u << 9), "ssse3");
  add(c & (1u << 19), "sse4_1");
  add(c & (1u << 20), "sse4_2");
  add(c & (1u << 23), "popcnt");
  // AVX also needs the operating system to save the wider registers (XCR0 bits 1 and 2; 5-7 for AVX-512).
  unsigned long long xcr0 = 0;
  if (c & (1u << 27)) {
    unsigned lo, hi;
    __asm__ volatile("xgetbv" : "=a"(lo), "=d"(hi) : "c"(0));
    xcr0 = ((unsigned long long)hi << 32) | lo;
  }
  bool avx = (c & (1u << 28)) && (xcr0 & 6) == 6;
  bool zmm = avx && (xcr0 & 0xE0) == 0xE0;
  if (!avx) return f;
  add(true, "avx");
  add(c & (1u << 29), "f16c");
  add(c & (1u << 12), "fma");
  unsigned max = __get_cpuid_max(0, nullptr);
  if (max < 7 || !__get_cpuid_count(7, 0, &a, &b, &c, &d)) return f;
  add(b & (1u << 5), "avx2");
  add(b & (1u << 8), "bmi2");
  add(zmm && (b & (1u << 16)), "avx512f");
  add(zmm && (b & (1u << 17)), "avx512dq");
  add(zmm && (b & (1u << 28)), "avx512cd");
  add(zmm && (b & (1u << 30)), "avx512bw");
  add(zmm && (b & (1u << 31)), "avx512vl");
  add(zmm && (c & (1u << 1)), "avx512vbmi");
  add(zmm && (c & (1u << 11)), "avx512_vnni");
  unsigned a1 = 0, b1 = 0, c1 = 0, d1 = 0;
  if (__get_cpuid_count(7, 1, &a1, &b1, &c1, &d1)) {
    add(a1 & (1u << 4), "avx_vnni");
    add(zmm && (a1 & (1u << 5)), "avx512_bf16");
  }
  return f;
}
#else
string cpu_flags() {
  std::ifstream f("/proc/cpuinfo");
  for (string l; std::getline(f, l);)
    if (l.rfind("flags", 0) == 0 && l.find(':') != string::npos) return l.substr(l.find(':') + 1);
  return "";
}
#endif

bool parse_manifest(const string &text, Manifest &m) {
  m = Manifest();
  std::istringstream in(text);
  string line;
  if (!std::getline(in, line) || line != "dan-prebuilt 1") return false;
  while (std::getline(in, line)) {
    std::istringstream w(line);
    string k;
    w >> k;
    if (k == "commit") {
      if (!(w >> m.commit) || !hex(m.commit, 40)) return false;
    } else if (k == "glibc") {
      if (!(w >> m.glibc) || !chars(m.glibc, ".", 16)) return false;
    } else if (k == "build") {
      Prebuilt b;
      string size, needs, extra;
      if (!(w >> b.gpu >> b.level >> b.file >> size >> b.sha256 >> needs) || (w >> extra)) return false;
      if (!chars(b.gpu, "", 16) || !chars(b.level, "-_.", 32) || !chars(b.file, "-_.", 100) || b.file[0] == '.' ||
          b.file[0] == '-' || size.size() > 10 || size.find_first_not_of("0123456789") != string::npos || !hex(b.sha256, 64))
        return false;
      b.size = std::atoll(size.c_str());
      if (b.size <= 0 || b.size > (256LL << 20)) return false;
      if (needs != "-") {
        std::istringstream n(needs);
        for (string f; std::getline(n, f, ',');) {
          if (!chars(f, "_.", 32)) return false;
          b.needs.push_back(f);
        }
      }
      m.builds.push_back(b);
    }
  }
  return !m.commit.empty() && !m.glibc.empty() && !m.builds.empty();
}

const Prebuilt *pick_prebuilt(const Manifest &m, const string &gpu, const string &cpu_flags) {
  string have = " " + cpu_flags + " ";
  for (char &c : have)
    if (c == '\t' || c == '\n') c = ' ';
  const Prebuilt *best = nullptr;
  for (const Prebuilt &b : m.builds) {
    if (b.gpu != gpu) continue;
    bool fits = true;
    for (const string &f : b.needs) fits = fits && have.find(" " + f + " ") != string::npos;
    if (fits) best = &b;
  }
  return best;
}
