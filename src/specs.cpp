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

string cpu_model() {
  std::ifstream c("/proc/cpuinfo");
  for (string line; std::getline(c, line);)
    if (line.rfind("model name", 0) == 0 && line.find(':') != string::npos) {
      string n = line.substr(line.find(':') + 1);
      size_t a = n.find_first_not_of(" \t");
      return a == string::npos ? "" : n.substr(a);
    }
  return "";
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
      {"Qwen3-ASR 0.6B (listens only)", HF "ggml-org/Qwen3-ASR-0.6B-GGUF/resolve/main/Qwen3-ASR-0.6B-Q8_0.gguf",
       HF "ggml-org/Qwen3-ASR-0.6B-GGUF/resolve/main/mmproj-Qwen3-ASR-0.6B-Q8_0.gguf", 1018},
      {"LFM2-Audio 1.5B", HF "ggml-org/LFM2-Audio-1.5B-GGUF/resolve/main/LFM2-Audio-1.5B-Q8_0.gguf",
       HF "ggml-org/LFM2-Audio-1.5B-GGUF/resolve/main/mmproj-LFM2-Audio-1.5B-Q8_0.gguf", 1578},
  };
  return v;
}

const std::vector<Candidate> &image_ladder() {
  static const std::vector<Candidate> v = {
      {"SDXS 512", HF "concedo/sdxs-512-tinySDdistilled-GGUF/resolve/main/sdxs-512-tinySDdistilled_Q8_0.gguf", nullptr, 683},
      {"SD-Turbo", HF "Green-Sky/SD-Turbo-GGUF/resolve/main/sd_turbo-f16-q8_0.gguf", nullptr, 2023},
      {"Stable Diffusion 1.5", HF "second-state/stable-diffusion-v1-5-GGUF/resolve/main/stable-diffusion-v1-5-pruned-emaonly-Q4_0.gguf", nullptr, 1566},
      {"SDXL-Turbo", HF "OlegSkutte/sdxl-turbo-GGUF/resolve/main/sd_xl_turbo_1.0.q8_0.gguf", nullptr, 4098},
  };
  return v;
}

const std::vector<Candidate> &video_ladder() {
  // Sizes include each model's text encoder and decoder.
  static const std::vector<Candidate> v = {
      {"Wan 2.1 1.3B Distill", HF "anonymous1436778242134213535654/Wan2.1-T2V-1.3B-Distill-Comfy/resolve/main/GGUF/wan2.1-t2v-1.3b-4step-distill-Q4_K_M.gguf", nullptr, 3864},
      {"Wan 2.1 1.3B Distill (Q8)", HF "anonymous1436778242134213535654/Wan2.1-T2V-1.3B-Distill-Comfy/resolve/main/GGUF/wan2.1-t2v-1.3b-4step-distill-Q8_0.gguf", nullptr, 4416},
      {"FastWan 2.2 5B", HF "Green-Sky/FastWan2.2-TI2V-5B-FullAttn-GGUF/resolve/main/FastWan2.2-TI2V-5B-q6_k.gguf", nullptr, 7091},
      {"HunyuanVideo 1.5", HF "jayn7/HunyuanVideo-1.5_T2V_480p-GGUF/resolve/main/480p_distilled/hunyuanvideo1.5_480p_t2v_cfg_distilled-Q4_K_M.gguf", nullptr, 10235},
      {"Wan 2.2 A14B (Q2)", HF "QuantStack/Wan2.2-T2V-A14B-GGUF/resolve/main/LowNoise/Wan2.2-T2V-A14B-LowNoise-Q2_K.gguf", nullptr, 15933},
      {"Wan 2.2 A14B", HF "QuantStack/Wan2.2-T2V-A14B-GGUF/resolve/main/LowNoise/Wan2.2-T2V-A14B-LowNoise-Q4_K_M.gguf", nullptr, 24635},
      {"LTX-2.5 (Q2)", HF "unsloth/LTX-2.5-GGUF/resolve/main/distilled/ltx-2.5-22b-distilled-Q2_K.gguf", nullptr, 25320},
      {"LTX-2.5", HF "unsloth/LTX-2.5-GGUF/resolve/main/distilled/ltx-2.5-22b-distilled-Q4_K_M.gguf", nullptr, 30445},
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
  if (&ladder == &voice_ladder()) {
    int64_t budget = model_budget(s);
    return budget >= 1404000000LL ? 1 : budget >= 270000000LL ? 0 : -1;
  }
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

std::vector<int> suggest_models(const std::vector<Candidate> &ladder, const Specs &s, size_t n) {
  std::vector<int> out;
  int best = suggest_model(ladder, s);
  int64_t budget = ladder_budget(ladder, s);
  if (best >= 0) out.push_back(best);
  std::vector<int> rest;
  for (size_t i = 0; i < ladder.size(); i++)
    if ((int)i != best && (int64_t)ladder[i].mb * 1000000 <= budget) rest.push_back((int)i);
  std::stable_sort(rest.begin(), rest.end(), [&](int a, int b) { return ladder[a].mb > ladder[b].mb; });
  for (int i : rest)
    if (out.size() < n) out.push_back(i);
  return out;
}

int pick_projector(const std::vector<RepoFile> &files) {
  int best = -1, top = -1;
  for (size_t i = 0; i < files.size(); i++) {
    string n = lower(base_name(files[i].path));
    if (n.find("mmproj") == string::npos) continue;
    int r = n.find("q8") != string::npos ? 3 : n.find("f16") != string::npos ? 2 : 1;
    if (r > top) top = r, best = (int)i;
  }
  return best;
}

static string kind_word(const string &w) {
  if (w == "chat" || w == "text" || w == "language" || w == "llm" || w == "main") return "text";
  if (w == "vision" || w == "visual" || w == "vlm") return "vision";
  if (w == "voice" || w == "speech" || w == "tts" || w == "asr") return "voice";
  if (w == "image" || w == "images" || w == "picture" || w == "drawing" || w == "art") return "image";
  if (w == "video" || w == "videos" || w == "animation") return "video";
  if (w == "audio" || w == "music" || w == "sound" || w == "sfx" || w == "sounds") return "audio";
  return "";
}

bool model_request(const string &text, ModelRequest &r) {
  r = ModelRequest();
  string t = trim(text);
  if (t.empty() || t.size() > 400 || t.find('\n') != string::npos) return false;
  while (!t.empty() && string(".?!").find(t.back()) != string::npos) t.pop_back();
  for (const char *p : {"please ", "can you ", "could you ", "would you ", "dan, ", "hey dan, ", "i want to ", "i'd like to ", "i would like to ", "let's ", "lets "})
    if (lower(t).rfind(p, 0) == 0) t = trim(t.substr(string(p).size()));
  std::vector<string> tok;
  std::istringstream in(t);
  for (string w; in >> w;) {
    while (!w.empty() && string(",;:\"'`()<>").find(w.back()) != string::npos) w.pop_back();
    while (!w.empty() && string("\"'`(<").find(w.front()) != string::npos) w.erase(0, 1);
    if (!w.empty()) tok.push_back(w);
  }
  if (tok.size() < 2 || tok.size() > 30) return false;
  string verb = lower(tok[0]);
  size_t start = 1;
  if (verb == "set" && lower(tok[1]) == "up") verb = "setup", start = 2;
  bool add = false;
  if (verb == "add" || verb == "install" || verb == "download" || verb == "get" || verb == "fetch" || verb == "setup") add = true;
  else if (!(verb == "switch" || verb == "change" || verb == "swap" || verb == "use" || verb == "load" || verb == "select" ||
             verb == "choose" || verb == "pick" || verb == "set" || verb == "replace" || verb == "try" || verb == "upgrade"))
    return false;

  int model_at = -1;
  string kind;
  for (size_t i = start; i < tok.size(); i++) {
    string w = lower(tok[i]);
    if (w == "type" || w == "types" || w == "command" || w == "commands" || w == "how") return false;
    if (w == "model" || w == "models" || w == "llm" || w == "vlm") {
      if (model_at < 0) model_at = (int)i;
      if (w == "vlm" && kind.empty()) kind = "vision";
      if (w == "llm" && kind.empty()) kind = "text";
    }
  }
  if (model_at < 0) return false;
  // The kind is named just before "model", or after "for".
  for (int i = model_at - 1; i >= (int)start && i >= model_at - 3 && kind.empty(); i--) kind = kind_word(lower(tok[i]));
  int kind_end = -1;
  if (kind.empty() && model_at + 2 < (int)tok.size() && lower(tok[model_at + 1]) == "for") {
    kind = kind_word(lower(tok[model_at + 2]));
    if (!kind.empty()) kind_end = model_at + 2;
  }
  for (size_t i = model_at + 1; i + 1 < tok.size() && kind.empty(); i++)
    if (lower(tok[i]) == "as" || lower(tok[i]) == "for")
      for (size_t j = i + 1; j < tok.size() && j <= i + 3; j++)
        if (!kind_word(lower(tok[j])).empty()) {
          kind = kind_word(lower(tok[j]));
          break;
        }
  // "use X as the image model"
  if (kind.empty())
    for (size_t i = model_at + 1; i < tok.size(); i++)
      if (lower(tok[i]) == "model" && i > 0) kind = kind_word(lower(tok[i - 1]));

  for (size_t i = start; i < tok.size(); i++) {
#ifdef _WIN32
    const string w = dan_user_path(tok[i]);
#else
    const string &w = tok[i];
#endif
    string lw = lower(w);
    bool url = lw.rfind("https://", 0) == 0;
    bool path = (w[0] == '/' || w.rfind("~/", 0) == 0 || w.rfind("./", 0) == 0) && lw.find(".gguf") != string::npos;
    bool repo = !url && !path && w.find('/') != string::npos && w[0] != '/' && w[0] != '~' && w[0] != '.' && !hf_repo_id(w).empty() &&
                (w.find('/', w.find('/') + 1) == string::npos || lw.find("huggingface.co/") != string::npos || lw.find("hf.co/") != string::npos);
    if (url || path || repo) {
      if (r.target.empty()) r.target = w;
      else if (r.extra.empty()) r.extra = w;
    }
  }

  if (r.target.empty()) {
    // Words after "to"/"with", or the words between the verb and "model".
    size_t from = tok.size(), to = tok.size();
    for (size_t i = model_at + 1; i < tok.size(); i++) {
      string w = lower(tok[i]);
      if (w == "to" || w == "with" || w == "named" || w == "called") {
        from = i + 1;
        break;
      }
    }
    if (from == tok.size()) {
      if (model_at > (int)start) from = start, to = model_at;
      else from = model_at + 1;
      if (from == (size_t)model_at + 1 && kind_end > 0) from = kind_end + 1;
    }
    static const char *const filler[] = {"the", "a", "an", "my", "your", "to", "me", "new", "another", "different", "other",
                                         "better", "best", "good", "some", "one", "please", "now", "generation", "generating",
                                         "effect", "effects", "over", "back", "for", "of", "this", "that", "current", "model",
                                         "models", "dan", "dan's", "compatible", "smaller", "bigger", "larger", "faster",
                                         "smarter", "newer", "latest", "recommended", "suggested", "which", "what", "any",
                                         "it", "as", "on", "in", "from", "and", "up", "into", "add-on", "addon", "i", "want",
                                         "something", "else", "again", "here", "please.", "download", "install", "switch",
                                         "change", "use", "load", "get", "add", "set", "next", "previous", "default", "old"};
    string name;
    for (size_t i = from; i < to; i++) {
      string w = lower(tok[i]);
      if (w == "and" || w == "please" || w == "for" || w == "that" || w == "which" || w == "so" || w == "because") break;
      if (w == "on" || w == "from") break;
      bool skip = !kind_word(w).empty() && (int)i < model_at && model_at - (int)i <= 3;
      for (const char *f : filler) skip |= w == f;
      if (!skip) name += (name.empty() ? "" : " ") + tok[i];
    }
    // "download the image model SD-Turbo"
    if (name.empty() && to == (size_t)model_at && model_at + 1 < (int)tok.size() && kind_end < 0) {
      string w = lower(tok[model_at + 1]);
      bool skip = false;
      for (const char *f : filler) skip |= w == f;
      if (!skip && w != "that" && w != "which" && w != "with" && w != "is")
        for (size_t i = model_at + 1; i < tok.size(); i++) {
          string x = lower(tok[i]);
          if (x == "and" || x == "please" || x == "for" || x == "from" || x == "on" || x == "that") break;
          name += (name.empty() ? "" : " ") + tok[i];
        }
    }
    r.target = name;
  }
  if (verb == "upgrade" && !r.target.empty()) return false;
  if (r.target.find('/') == string::npos && model_at > (int)start && (lower(tok[model_at - 1]) == "a" || lower(tok[model_at - 1]) == "an") &&
      model_at + 1 < (int)tok.size() && lower(tok[model_at + 1]) == "to")
    return false;  // "use a model to predict ..."
  if (kind.empty() && r.target.find('/') == string::npos) {
    // Without a model type, only short requests clearly about switching models count.
    if (tok.size() > 10 || verb == "try" || verb == "set" || verb == "replace") return false;
    if (r.target.empty() && (verb == "use" || verb == "get" || verb == "add" || verb == "pick" || verb == "choose" || verb == "select")) return false;
    if (r.target.empty() && (size_t)model_at + 1 < tok.size() && lower(tok.back()) != "please" && lower(tok.back()) != "now") return false;
  }
  r.kind = kind.empty() ? "text" : kind;
  r.typed = !kind.empty();
  r.add = add;
  return true;
}
