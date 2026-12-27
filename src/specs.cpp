#include "specs.h"

#include "store.h"

#include <algorithm>
#include <cctype>
#include <cstdio>
#include <cstdlib>
#include <fstream>
#include <initializer_list>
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

#define HF "https://huggingface.co/"

const std::vector<Candidate> &chat_ladder() {
  static const std::vector<Candidate> v = {
      {"Qwen3.5 0.8B", HF "unsloth/Qwen3.5-0.8B-GGUF/resolve/main/Qwen3.5-0.8B-Q4_K_M.gguf", nullptr, 532},
      {"LFM3 1.7B", HF "LiquidAI/LFM3-1.7B-GGUF/resolve/main/LFM3-1.7B-Q4_K_M.gguf", nullptr, 1099},
      {"LFM3 1.7B (Q8)", HF "LiquidAI/LFM3-1.7B-GGUF/resolve/main/LFM3-1.7B-Q8_0.gguf", nullptr, 1846},
      {"Qwen3.5 4B", HF "unsloth/Qwen3.5-4B-GGUF/resolve/main/Qwen3.5-4B-Q4_K_M.gguf", nullptr, 2740},
      {"Qwen3.5 9B", HF "unsloth/Qwen3.5-9B-GGUF/resolve/main/Qwen3.5-9B-Q4_K_M.gguf", nullptr, 5680},
      {"Qwen3.5 27B", HF "unsloth/Qwen3.5-27B-GGUF/resolve/main/Qwen3.5-27B-Q4_K_M.gguf", nullptr, 16740},
  };
  return v;
}

const std::vector<Candidate> &vision_ladder() {
  static const std::vector<Candidate> v = {
      {"LFM3-VL 2B", HF "LiquidAI/LFM3-VL-2B-GGUF/resolve/main/LFM3-VL-2B-QAD-Q4_0.gguf",
       HF "LiquidAI/LFM3-VL-2B-GGUF/resolve/main/mmproj-LFM3-VL-2B-Q8_0.gguf", 1252},
      {"LFM3-VL 2B (Q8)", HF "LiquidAI/LFM3-VL-2B-GGUF/resolve/main/LFM3-VL-2B-Q8_0.gguf",
       HF "LiquidAI/LFM3-VL-2B-GGUF/resolve/main/mmproj-LFM3-VL-2B-Q8_0.gguf", 2049},
      {"Qwen3-VL 4B", HF "Qwen/Qwen3-VL-4B-Instruct-GGUF/resolve/main/Qwen3VL-4B-Instruct-Q4_K_M.gguf",
       HF "Qwen/Qwen3-VL-4B-Instruct-GGUF/resolve/main/mmproj-Qwen3VL-4B-Instruct-Q8_0.gguf", 2950},
      {"Qwen3-VL 8B", HF "Qwen/Qwen3-VL-8B-Instruct-GGUF/resolve/main/Qwen3VL-8B-Instruct-Q4_K_M.gguf",
       HF "Qwen/Qwen3-VL-8B-Instruct-GGUF/resolve/main/mmproj-Qwen3VL-8B-Instruct-Q8_0.gguf", 5779},
  };
  return v;
}

const std::vector<Candidate> &voice_ladder() {
  static const std::vector<Candidate> v = {
      {"Kokoro 82M (speaks only)", HF "ggml-org/Kokoro-82M-GGUF/resolve/main/Kokoro-82M-F32.gguf",
       HF "ggml-org/Kokoro-82M-GGUF/resolve/main/mmproj-Kokoro-82M-F16.gguf", 270},
      {"LFM3-Audio 2B", HF "LiquidAI/LFM3-Audio-2B-GGUF/resolve/main/LFM3-Audio-2B-Q4_K_M.gguf",
       HF "LiquidAI/LFM3-Audio-2B-GGUF/resolve/main/mmproj-LFM3-Audio-2B-Q8_0.gguf", 1404},
  };
  return v;
}

const std::vector<Candidate> &image_ladder() {
  static const std::vector<Candidate> v = {
      {"SDXS 512", HF "concedo/sdxs-512-tinySDdistilled-GGUF/resolve/main/sdxs-512-tinySDdistilled_Q8_0.gguf", nullptr, 683},
      {"SD-Turbo", HF "Green-Sky/SD-Turbo-GGUF/resolve/main/sd_turbo-f16-q8_0.gguf", nullptr, 2023},
  };
  return v;
}

const std::vector<Candidate> &video_ladder() {
  // Sizes include the shared 2.9 GB text encoder and decoder.
  static const std::vector<Candidate> v = {
      {"Wan 2.1 1.3B Distill", HF "anonymous1436778242134213535654/Wan2.1-T2V-1.3B-Distill-Comfy/resolve/main/GGUF/wan2.1-t2v-1.3b-4step-distill-Q4_K_M.gguf", nullptr, 3864},
      {"Wan 2.1 1.3B Distill (Q8)", HF "anonymous1436778242134213535654/Wan2.1-T2V-1.3B-Distill-Comfy/resolve/main/GGUF/wan2.1-t2v-1.3b-4step-distill-Q8_0.gguf", nullptr, 4416},
      {"FastWan 2.2 5B", HF "Green-Sky/FastWan2.2-TI2V-5B-FullAttn-GGUF/resolve/main/FastWan2.2-TI2V-5B-q6_k.gguf", nullptr, 7091},
  };
  return v;
}

const std::vector<Candidate> &audio_ladder() {
#define AUD HF "audio-cpp/audio.cpp-gguf/resolve/main/"
  static const std::vector<Candidate> v = {
      {"Stable Audio 3 Small SFX", AUD "Stable-Audio-3-Small-SFX-GGUF/stable-audio-3-small-sfx-q8_0.gguf", nullptr, 1683},
      {"Stable Audio 3 Small Music", AUD "Stable-Audio-3-Small-Music-GGUF/stable-audio-3-small-music-q8_0.gguf", nullptr, 1683},
      {"Stable Audio 3 Medium", AUD "Stable-Audio-3-Medium-GGUF/stable-audio-3-medium-q8_0.gguf", nullptr, 3582},
  };
  return v;
}

int64_t ladder_budget(const std::vector<Candidate> &ladder, const Specs &s) {
  // Media models load their parts one after another, so memory and disk are the limits.
  if (&ladder == &video_ladder() || &ladder == &audio_ladder()) return hard_limit(s);
  return model_budget(s);
}

int suggest_image(const Specs &s) {
  int64_t budget = model_budget(s);
  // Larger image models are slow on a CPU, so only roomy machines get one.
  if (budget >= 4000000000LL && s.cpus >= 8) return 1;
  return budget >= 683000000LL ? 0 : -1;
}

int best_upgrade(const std::vector<Candidate> &ladder, const Specs &s, const string &current, int64_t current_size) {
  int64_t budget = ladder_budget(ladder, s);
  string cur = lower(base_name(current));
  int have = -1;
  for (size_t i = 0; i < ladder.size(); i++)
    if (!cur.empty() && lower(url_model_name(ladder[i].url)) == cur) have = (int)i;
  int best = -1;
  for (size_t i = 0; i < ladder.size(); i++) {
    int64_t size = (int64_t)ladder[i].mb * 1000000;
    if (size > budget) continue;
    if (have >= 0 ? (int)i <= have : (!cur.empty() && size <= current_size + current_size / 10)) continue;
    best = (int)i;
  }
  return best;
}

int suggest_model(const std::vector<Candidate> &ladder, const Specs &s) {
  if (&ladder == &image_ladder()) return suggest_image(s);
  if (&ladder == &audio_ladder()) {
    int64_t budget = ladder_budget(ladder, s);
    if (budget >= 3582000000LL && s.cpus >= 12) return 2;
    return budget >= 1683000000LL ? 0 : -1;
  }
  if (&ladder == &video_ladder()) {
    int64_t budget = ladder_budget(ladder, s);
    if (budget >= 7091000000LL && s.cpus >= 12) return 2;
    return budget >= 3864000000LL ? 0 : -1;
  }
  return best_upgrade(ladder, s, "", 0);
}

static string addon_kind(const string &l) {
  auto has = [&](const char *k) { return l.find(k) != string::npos; };
  if (has("video")) return "video";
  if (has("music") || has("sound effect") || has("sfx") || has("audio generation") || has("audio model") || has("audio add") || has("sound generation"))
    return "audio";
  if (has("vision") || has("image reading") || has("image understanding")) return "vision";
  if (has("voice") || has("speech") || has("audio") || has("tts")) return "voice";
  if (has("image") || has("picture") || has("drawing")) return "image";
  if (has("text") || has("chat")) return "text";
  return "";
}

bool addon_request(const string &text, string &arg) {
  string l = lower(trim(text));
  if (l.size() > 100) return false;
  while (!l.empty() && string(".?!").find(l.back()) != string::npos) l.pop_back();
  for (const char *p : {"please ", "can you ", "could you ", "dan, ", "hey dan, "})
    if (l.rfind(p, 0) == 0) l.erase(0, string(p).size());
  auto starts = [&](std::initializer_list<const char *> ps) {
    for (const char *p : ps)
      if (l.rfind(p, 0) == 0) return true;
    return false;
  };
  auto has = [&](const char *k) { return l.find(k) != string::npos; };
  if (l.find('/') != string::npos) return false;  // a Hugging Face repo or a path
  string kind = addon_kind(l);
  bool addon = has("add-on") || has("addon") || has("add on");
  bool model = has("model");
  bool about_models = model || addon;
  if (about_models && (starts({"suggest ", "recommend ", "what model", "which model", "what add", "which add", "show me the add",
                               "show add", "list add", "list the add", "what are the add"}) ||
                       (starts({"what ", "which "}) && model && (has("should i") || has("fit") || has("suggest") || has("recommend") || has("best for"))))) {
    arg = kind.empty() ? "" : "suggest " + kind;
    return true;
  }
  if (kind.empty()) return false;
  bool feature = about_models || has("image generation") || has("video generation") || has("audio generation") || has("music generation") || has("sound effect generation") || has("voice input") || l.find("vision") != string::npos ||
                 l == "add voice" || l == "install voice" || l == "enable voice" || l == "download voice";
  if (!feature) return false;
  if (kind != "text" && starts({"remove ", "uninstall ", "delete "})) {
    arg = "remove " + kind;
    return true;
  }
  if (starts({"add ", "install ", "download ", "get ", "enable ", "set up ", "setup "})) {
    if (kind == "text" && !model) return false;
    if (has("type")) return false;  // adding a vision model type
    arg = kind;
    return true;
  }
  return false;
}
