#include "specs.h"

#include "store.h"

#include <algorithm>
#include <cctype>
#include <cstdio>
#include <cstdlib>
#include <fstream>
#include <sstream>
#include <sys/statvfs.h>
#include <thread>

using std::string;

Specs read_specs(const string &data_dir) {
  Specs s;
  std::ifstream f("/proc/meminfo");
  string line;
  while (std::getline(f, line)) {
    long long kb = 0;
    if (std::sscanf(line.c_str(), "MemTotal: %lld", &kb) == 1) s.ram_total = kb * 1024;
    if (std::sscanf(line.c_str(), "MemAvailable: %lld", &kb) == 1) s.ram_free = kb * 1024;
  }
  struct statvfs v;
  if (statvfs(data_dir.c_str(), &v) == 0) s.disk_free = (int64_t)v.f_bavail * (int64_t)v.f_frsize;
  s.cpus = std::max(1, (int)std::thread::hardware_concurrency());
  std::ifstream c("/proc/cpuinfo");
  while (std::getline(c, line))
    if (line.rfind("flags", 0) == 0) {
      s.avx2 = line.find(" avx2") != string::npos;
      break;
    }
  return s;
}

string describe_specs(const Specs &s) {
  return human_size((double)s.ram_free) + " of " + human_size((double)s.ram_total) + " RAM free, " +
         std::to_string(s.cpus) + " CPU threads" + (s.avx2 ? " (AVX2)" : "") + ", " +
         human_size((double)s.disk_free) + " disk free";
}

static int64_t hard_limit(const Specs &s) {
  const int64_t gb = 1000000000;
  // Leave room for the context and the rest of the system.
  int64_t ram = (int64_t)(s.ram_free * 0.7) - gb / 2;
  int64_t disk = s.disk_free - gb;
  return std::max<int64_t>(0, std::min(ram, disk));
}

int64_t model_budget(const Specs &s) {
  // CPU inference speed depends mostly on model size and core count.
  int64_t cpu = std::max<int64_t>(1000000000, (int64_t)s.cpus * (s.avx2 ? 600000000LL : 300000000LL));
  return std::min(hard_limit(s), cpu);
}

static bool candidate(const RepoFile &f) {
  string n = lower(base_name(f.path));
  if (f.size <= 0) return false;
  for (const char *bad : {"mmproj", "imatrix", "-of-0", "mtp", "draft", "eagle", "vocab", "lora", "projector", "q4_0_4_4", "q4_0_4_8", "q4_0_8_8"})
    if (n.find(bad) != string::npos) return false;
  return true;
}

// A rough quality rank for a quantization name.
static int quant_rank(const string &path) {
  string n = lower(base_name(path));
  auto has = [&](const char *k) { return n.find(k) != string::npos; };
  if (has("f32")) return 0;
  if (has("bf16") || has("f16")) return 1;
  if (has("q8")) return 9;
  if (has("q6")) return 8;
  if (has("q5")) return 7;
  if (has("q4_k_m") || has("qad")) return 6;
  if (has("q4")) return 5;
  if (has("q3")) return 3;
  if (has("q2") || has("q1")) return 1;
  return 4;
}

int best_gguf(const std::vector<RepoFile> &files, const Specs &s, string &why) {
  int64_t budget = model_budget(s), limit = hard_limit(s);
  int best = -1, smallest = -1;
  for (size_t i = 0; i < files.size(); i++) {
    const RepoFile &f = files[i];
    if (!candidate(f)) continue;
    if (smallest < 0 || f.size < files[smallest].size) smallest = (int)i;
    if (f.size > budget) continue;
    int r = quant_rank(f.path);
    if (best < 0 || r > quant_rank(files[best].path) || (r == quant_rank(files[best].path) && f.size > files[best].size))
      best = (int)i;
  }
  if (smallest < 0) {
    why = "It has no usable GGUF model files.";
    return -1;
  }
  if (best < 0) {
    // Everything is slower than ideal; take the smallest that still fits in memory and on disk.
    if (files[smallest].size > limit) {
      why = "None of its GGUF files fit this computer. The smallest is " + human_size((double)files[smallest].size) +
            " and the limit here is " + human_size((double)limit) + ".";
      return -1;
    }
    best = smallest;
    why = "The smallest file, since all of them are large for " + describe_specs(s) + ".";
    return best;
  }
  why = "Picked to fit " + describe_specs(s) + ".";
  return best;
}

string mentioned_repo(const string &text) {
  string l = " " + lower(text) + " ";
  bool wants = false;
  for (const char *k : {"download", "switch", "change", "use ", "load", "install", "get ", "fetch", "swap", "try ",
                        "pick", "replace", "grab", "move to", "go to", "set "})
    if (l.find(k) != string::npos) wants = true;
  if (!wants) return "";
  bool hf = l.find("hugging face") != string::npos || l.find("huggingface") != string::npos ||
            l.find("hf.co/") != string::npos || l.find(" hf ") != string::npos;
  std::istringstream in(text);
  string w;
  while (in >> w) {
    while (!w.empty() && string(".,;:!?\"'`()<>").find(w.back()) != string::npos) w.pop_back();
    while (!w.empty() && string("\"'`(<").find(w.front()) != string::npos) w.erase(0, 1);
    if (w.find('/') == string::npos || w[0] == '/' || w[0] == '~' || w[0] == '.') continue;
    string id = hf_repo_id(w);
    if (id.empty()) continue;
    string lw = lower(w);
    bool url = lw.find("huggingface.co/") != string::npos || lw.find("hf.co/") != string::npos;
    if (!url && w.find('/', w.find('/') + 1) != string::npos) continue;
    if (!hf && lw.find("gguf") == string::npos) continue;
    if (lw.size() > 5 && lw.compare(lw.size() - 5, 5, ".gguf") == 0 && !url) continue;
    return id;
  }
  return "";
}
