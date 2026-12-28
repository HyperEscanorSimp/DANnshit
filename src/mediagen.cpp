#include "mediagen.h"

#include "models.h"
#include "store.h"

#include <algorithm>
#include <cctype>
#include <cstdio>
#include <cstdlib>
#include <initializer_list>
#include <filesystem>
#include <thread>

namespace fs = std::filesystem;
using std::string;

#define HF "https://huggingface.co/"
static const char *const kVideoEncoderUrl = HF "city96/umt5-xxl-encoder-gguf/resolve/main/umt5-xxl-encoder-Q3_K_S.gguf";
#define TAE "https://raw.githubusercontent.com/madebyollin/taehv/9055eee0391548d1787938d040a161cbe396bf98/safetensors/"
#define LTX HF "unsloth/LTX-2.5-GGUF/resolve/main/"

static bool has(const string &s, const char *k) { return s.find(k) != string::npos; }

// Letters and digits only, so "LTX-2.5" and "ltx_25" compare alike.
static string squash(const string &s) {
  string o;
  for (unsigned char c : lower(s))
    if (std::isalnum(c)) o += (char)c;
  return o;
}

string video_family(const string &model) {
  string n = squash(base_name(model));
  if (has(n, "ltx25") || has(n, "ltxv25")) return "ltx";
  if (has(n, "hunyuanvideo15") || has(n, "hunyuan15") || has(n, "hy15") || has(n, "hyvideo15")) return "hunyuan";
  if (!has(n, "wan")) return "";
  if (has(n, "lownoise") || has(n, "highnoise")) return "a14b";
  if (has(n, "ti2v") || (has(n, "wan22") && has(n, "5b"))) return "wan5b";
  return "wan";
}

string video_problem(const string &model) {
  string name = base_name(model), n = squash(name), f = video_family(name);
  if (has(n, "kandinsky")) return "The video engine does not support Kandinsky video models.";
  if (has(n, "umt5") || has(n, "t5xxl") || has(n, "vae") || has(n, "gemma") || has(n, "byt5") || has(n, "lora") ||
      has(n, "upscal") || has(n, "textencoder") || has(n, "connector"))
    return name + " is a companion file. Name the video model itself.";
  if (f.empty())
    return name + " is not a supported video model. DAN runs Wan 2.1, Wan 2.2, LTX-2.5 and HunyuanVideo 1.5 GGUF models.";
  if (has(n, "highnoise")) return name + " is the high-noise half of a Wan 2.2 A14B model. Name its low-noise file.";
  if (has(n, "i2v") && !has(n, "ti2v")) return name + " only animates images. Pick a text-to-video model.";
  if (has(n, "vace") || has(n, "s2v") || has(n, "animate") || has(n, "flf2v"))
    return name + " is a special-purpose video model. Pick a text-to-video model.";
  return "";
}

string video_pair(const string &model) {
  string o = model;
  bool found = false;
  const char *pairs[][2] = {{"LowNoise", "HighNoise"}, {"lownoise", "highnoise"}, {"LOWNOISE", "HIGHNOISE"},
                            {"low_noise", "high_noise"}, {"Low_Noise", "High_Noise"}, {"low-noise", "high-noise"},
                            {"Low-Noise", "High-Noise"}, {"lowNoise", "highNoise"}};
  for (auto &p : pairs) {
    string from = p[0], to = p[1];
    for (size_t at = o.find(from); at != string::npos; at = o.find(from, at + to.size())) {
      o.replace(at, from.size(), to);
      found = true;
    }
  }
  return found ? o : "";
}

static std::vector<string> ggufs(const string &dir) {
  std::vector<string> v;
  std::error_code ec;
  for (fs::directory_iterator it(dir, ec), end; !ec && it != end; it.increment(ec))
    if (lower(it->path().extension().string()) == ".gguf") v.push_back(it->path().string());
  std::sort(v.begin(), v.end());
  return v;
}

std::vector<string> video_models(const string &data_dir) { return ggufs(data_dir + "/video"); }

struct Part {
  const char *flag, *file, *url;
  int mb;
};

#define LIGHT HF "lightx2v/Wan2.2-Lightning/resolve/main/Wan2.2-T2V-A14B-4steps-lora-rank64-Seko-V2.0/"

static bool is_fast(const string &model) {
  string n = lower(base_name(model));
  return has(n, "distill") || has(n, "causvid") || has(n, "self-forcing") || has(n, "turbo") || has(n, "lightning") ||
         has(n, "lightx2v") || has(n, "4step") || has(n, "4-step") || has(n, "rapid");
}

static std::vector<Part> parts_for(const string &model) {
  string family = video_family(model);
  if (family == "ltx")
    return {{"--llm", "ltx25-gemma4.gguf", HF "AboubakrSO/ltx-2.5-gemma4-12b-text-encoder-GGUF/resolve/main/gemma4-12b-with-proj-ltx-2.5-Q8_0.gguf", 15044},
            {"--vae", "ltx25-vae.safetensors", LTX "vae/ltx-2.5-video-vae-conv-bf16.safetensors", 1452},
            {"--audio-vae", "ltx25-audio-vae.safetensors", LTX "vae/ltx-2.5-audio-vae-bf16.safetensors", 365}};
  if (family == "hunyuan")
    return {{"--llm", "qwen2.5-vl-7b.gguf", HF "mradermacher/Qwen2.5-VL-7B-Instruct-GGUF/resolve/main/Qwen2.5-VL-7B-Instruct.Q4_K_M.gguf", 4683},
            {"--t5xxl", "byt5-glyphxl.safetensors", HF "Comfy-Org/HunyuanVideo_1.5_repackaged/resolve/main/split_files/text_encoders/byt5_small_glyphxl_fp16.safetensors", 439},
            {"--tae", "taehv1_5.safetensors", TAE "taehv1_5.safetensors", 23}};
  Part umt5{"--t5xxl", "umt5-xxl-encoder.gguf", kVideoEncoderUrl, 2858};
  if (family == "wan5b") return {umt5, {"--tae", "taew2_2.safetensors", TAE "taew2_2.safetensors", 23}};
  std::vector<Part> v = {umt5, {"--tae", "taew2_1.safetensors", TAE "taew2_1.safetensors", 23}};
  if (family == "a14b" && !is_fast(model)) {
    v.push_back({nullptr, "a14b-fast-low.safetensors", LIGHT "low_noise_model.safetensors", 1227});
    v.push_back({nullptr, "a14b-fast-high.safetensors", LIGHT "high_noise_model.safetensors", 1227});
  }
  return v;
}

static string part_path(const string &data_dir, const char *file) { return data_dir + "/video/parts/" + file; }

string video_pair_path(const string &data_dir, const string &model) {
  string p = video_pair(base_name(model));
  return p.empty() ? "" : data_dir + "/video/parts/" + p;
}

std::vector<std::pair<string, string>> video_parts(const string &data_dir, const string &model, const string &source) {
  std::vector<std::pair<string, string>> v;
  string f = video_family(model);
  if (f == "a14b") {
    string d = video_pair_path(data_dir, model);
    if (!d.empty() && !file_exists(d)) v.push_back({source.empty() ? "" : video_pair(source), d});
  }
  for (auto &p : parts_for(model)) {
    string d = part_path(data_dir, p.file);
    if (!file_exists(d)) v.push_back({p.url, d});
  }
  return v;
}

int video_parts_mb(const string &model, bool missing_only, const string &data_dir) {
  int mb = 0;
  for (auto &p : parts_for(model))
    if (!missing_only || !file_exists(part_path(data_dir, p.file))) mb += p.mb;
  return mb;
}

VideoClip default_clip(int cpus, long long ram, bool gpu) {
  const long long gb = 1000000000LL;
  if (gpu && ram >= 12 * gb) return {832, 480, 3, true};
  if (cpus >= 12 && ram >= 24 * gb) return {640, 384, 2};
  if (cpus >= 8 && ram >= 12 * gb) return {512, 320, 2};
  return {448, 256, 2};
}

bool parse_clip_size(const string &text, VideoClip &c) {
  string t = lower(trim(text));
  struct P { const char *n; int w, h; } presets[] = {
      {"tiny", 320, 192}, {"small", 448, 256}, {"medium", 512, 320}, {"large", 640, 384},
      {"480p", 832, 480}, {"720p", 1280, 704}, {"hd", 1280, 704}};
  for (auto &p : presets)
    if (t == p.n) return c.w = p.w, c.h = p.h, true;
  int w = 0, h = 0;
  char x = 0, extra = 0;
  if (std::sscanf(t.c_str(), "%d%c%d%c", &w, &x, &h, &extra) != 3 || (x != 'x' && x != '*')) return false;
  if (w < 128 || h < 128 || w > 1280 || h > 1280) return false;
  c.w = (w + 16) / 32 * 32, c.h = (h + 16) / 32 * 32;
  return true;
}

static int threads_for(int threads) { return threads > 0 ? threads : std::max(1, std::min(8, (int)std::thread::hardware_concurrency())); }

void read_progress(const string &chunk, string &pending, GenProgress &p) {
  pending += chunk;
  size_t at;
  while ((at = pending.find_first_of("\r\n")) != string::npos) {
    string l = pending.substr(0, at);
    pending.erase(0, at + 1);
    size_t k = l.find("sampling started");
    if (k != string::npos) {
      p.phase = 1;
      size_t s = l.find("steps=");
      if (s != string::npos) {
        int n = std::atoi(l.c_str() + s + 6);
        p.steps = p.before + n * (1 + p.more);
      }
      continue;
    }
    if (has(l, "sample completed") || has(l, "sampling completed")) {
      if (p.more > 0) {
        p.more--;
        p.before = p.step.load();
        continue;
      }
      p.phase = 2;
      continue;
    }
    if (p.phase != 1) continue;
    size_t bar = l.rfind('|');
    if (bar == string::npos) continue;
    int a = 0, b = 0;
    double r = 0;
    char unit[8] = {0};
    if (std::sscanf(l.c_str() + bar + 1, " %d/%d - %lf%7s", &a, &b, &r, unit) == 4 && b > 0) {
      string u = unit;
      double ms = u.rfind("s/it", 0) == 0 ? r * 1000 : u.rfind("it/s", 0) == 0 && r > 0 ? 1000 / r : 0;
      if (ms <= 0) continue;
      p.step = p.before + a, p.steps = p.before + b * (1 + p.more), p.sample_ms = (long long)ms;
    }
  }
  if (pending.size() > 4096) pending.clear();
}

static string engine_error(const string &what, const string &log) {
  size_t e = log.rfind("[E]");
  if (e == string::npos) e = log.rfind("error");
  string why = e == string::npos ? "" : trim(log.substr(e, log.find('\n', e) - e));
  return what + " generation failed." + (why.empty() ? "" : " " + why.substr(0, 200));
}

std::vector<string> video_args(const string &engine, const string &data_dir, const string &model, const string &prompt,
                               const string &out, int threads, const VideoClip &clip) {
  string n = lower(base_name(model)), f = video_family(model);
  int fps = f == "ltx" || f == "wan5b" ? 24 : f == "hunyuan" ? 24 : 16;
  if (!clip.smooth) fps /= 2;
  int step = f == "ltx" ? 8 : 4;
  int frames = std::max(step, (clip.secs * fps + step / 2) / step * step) + 1;
  std::vector<string> a = {engine, "-M", "vid_gen", "--diffusion-model", model};
  if (f == "a14b") a.insert(a.end(), {"--high-noise-diffusion-model", video_pair_path(data_dir, model)});
  for (auto &p : parts_for(model))
    if (p.flag) a.insert(a.end(), {p.flag, part_path(data_dir, p.file)});
  bool fast = is_fast(model);
  string text = prompt;
  if (f == "a14b" && !fast) {
    a.insert(a.end(), {"--lora-model-dir", data_dir + "/video/parts"});
    text += "<lora:a14b-fast-low:1><lora:|high_noise|a14b-fast-high:1>";
  }
  a.insert(a.end(), {"-p", text, "-o", out, "-W", std::to_string(clip.w), "-H", std::to_string(clip.h),
                     "--video-frames", std::to_string(frames), "--fps", std::to_string(fps),
                     "-s", "-1", "-t", std::to_string(threads_for(threads))});
  std::vector<string> s;
  if (f == "ltx") {
    if (fast) s = {"--sampling-method", "euler_a", "--steps", "8", "--cfg-scale", "1",
                   "--sigmas", "1.0,0.99375,0.9875,0.98125,0.975,0.909375,0.725,0.421875,0.0"};
    else s = {"--sampling-method", "euler", "--steps", "20", "--cfg-scale", "3", "-n", "worst quality, low quality, blurry, distorted, artifacts"};
    s.push_back("--vae-tiling");
  } else if (f == "hunyuan") {
    bool big = has(n, "720");
    s = {"--sampling-method", "euler", "--steps", fast ? "12" : "16", "--cfg-scale", fast ? "1" : "6", "--flow-shift", big ? "9" : "5"};
  } else if (f == "a14b") {
    s = {"--sampling-method", "euler", "--steps", "2", "--high-noise-steps", "2", "--cfg-scale", "1", "--flow-shift", "5"};
  } else if (has(n, "fastwan")) s = {"--sampling-method", "lcm", "--steps", "3", "--cfg-scale", "1", "--sigmas", "1,0.757,0.522,0"};
  else if (fast) s = {"--sampling-method", "euler", "--steps", "4", "--cfg-scale", "1", "--flow-shift", "7"};
  else s = {"--sampling-method", "euler", "--steps", "12", "--cfg-scale", "6", "--flow-shift", "3"};
  a.insert(a.end(), s.begin(), s.end());
  if (has(engine, "gpu") && (f == "a14b" || f == "ltx" || f == "hunyuan")) a.push_back("--offload-to-cpu");
  return a;
}

string generate_video(const string &engine, const string &data_dir, const string &model, const string &prompt,
                      const string &out, int threads, std::atomic<int> *pid, GenProgress &progress, const VideoClip &clip) {
  std::vector<string> a = video_args(engine, data_dir, model, prompt, out, threads, clip);
  string log, pending;
  progress.more = video_family(model) == "a14b" ? 1 : 0;
  progress.before = 0;
  int rc = capture_live(a, log, pid, [&](const string &c) { read_progress(c, pending, progress); });
  if (rc == 0 && file_exists(out)) return "";
  return engine_error("Video", log);
}

static string request_for(const string &text, std::initializer_list<const char *> starts) {
  string t = trim(text), l = lower(t);
  if (t.size() > 400) return "";
  size_t skip = 0;
  for (const char *p : {"please ", "can you ", "could you ", "dan, "})
    if (l.compare(skip, string(p).size(), p) == 0) skip += string(p).size();
  for (const char *s : starts) {
    string k = s;
    if (l.compare(skip, k.size(), k) != 0) continue;
    string q = trim(t.substr(skip + k.size()));
    while (!q.empty() && (q.back() == '?' || q.back() == '.' || q.back() == '!')) q.pop_back();
    return trim(q);
  }
  return "";
}

string clip_request(const string &text) {
  string l = lower(trim(text));
  if (l.size() > 80) return "";
  while (!l.empty() && (l.back() == '.' || l.back() == '!' || l.back() == '?')) l.pop_back();
  for (const char *p : {"please ", "can you ", "could you ", "dan, "})
    if (l.rfind(p, 0) == 0) l = l.substr(string(p).size());
  auto take = [&](std::initializer_list<const char *> starts, string &rest) {
    for (const char *s : starts)
      if (l.rfind(s, 0) == 0) return rest = trim(l.substr(string(s).size())), true;
    return false;
  };
  string verb, r;
  if (!take({"set ", "change ", "make ", "use ", "reset ", "switch "}, verb)) return "";
  bool reset = l.rfind("reset ", 0) == 0;
  l = verb;
  if (l.rfind("the ", 0) == 0) l = l.substr(4);
  if (l.rfind("my ", 0) == 0) l = l.substr(3);
  auto value = [](string v) {
    for (const char *p : {"to ", "at ", "as "})
      if (v.rfind(p, 0) == 0) v = trim(v.substr(string(p).size()));
    return v;
  };
  auto seconds = [](const string &v) -> string {
    int n = 0;
    char unit[16] = {0}, more[16] = {0};
    int got = std::sscanf(v.c_str(), "%d %15s %15s", &n, unit, more);
    string u = unit;
    if (got < 1 || n < 1 || n > 10) return "";
    if (got >= 2 && u != "s" && u != "sec" && u != "secs" && u != "second" && u != "seconds") return "";
    if (got == 3 && string(more) != "long") return "";
    return "length " + std::to_string(n);
  };
  auto size = [](const string &v) -> string {
    if (v == "auto" || v == "automatic" || v == "default") return "size auto";
    VideoClip c;
    return parse_clip_size(v, c) ? "size " + v : "";
  };
  if (take({"video clip size", "video size", "video resolution", "clip size", "clip resolution"}, r))
    return reset && r.empty() ? "size auto" : size(value(r));
  if (take({"video clip length", "video length", "video duration", "clip length", "clip duration"}, r))
    return reset && r.empty() ? "length auto" : seconds(value(r));
  if (take({"videos ", "video clips ", "clips "}, r)) {
    string v = seconds(r);
    if (!v.empty() && r.find("sec") != string::npos) return v;
    return size(r);
  }
  return "";
}

string video_request(const string &text) {
  return request_for(text, {"generate a video of ", "create a video of ", "make a video of ", "generate video of ",
                            "make me a video of ", "generate a short video of ", "create a short video of ",
                            "make a short video of ", "generate an animation of ", "create an animation of ",
                            "make an animation of ", "generate a clip of ", "make a clip of "});
}

#ifdef _WIN32
const char *const kAudioEngineUrl = "https://github.com/0xShug0/audio.cpp/releases/download/v0.9.9/audio-v0.9.9-bin-windows-x64-cpu-portable.zip";
const char *const kAudioGpuEngineUrl = "https://github.com/0xShug0/audio.cpp/releases/download/v0.9.9/audio-v0.9.9-bin-windows-x64-vulkan-portable.zip";
static const char *const kAudioEngineSha = "ff5bd6f59d5ab11b765f0b1253df74da63b4edf153845d68064ddfa2decc410f";
static const char *const kAudioGpuEngineSha = "99e8a05111441e504b9c3df7a4f8c4a3d79abc3fd2c4ea14e50d09e11718295f";
#else
const char *const kAudioEngineUrl = "https://github.com/0xShug0/audio.cpp/releases/download/v0.9.9/audio-v0.9.9-bin-ubuntu-x64-cpu-portable.tar.gz";
const char *const kAudioGpuEngineUrl = "https://github.com/0xShug0/audio.cpp/releases/download/v0.9.9/audio-v0.9.9-bin-ubuntu-x64-vulkan-portable.tar.gz";
static const char *const kAudioEngineSha = "a5bd44b4b24f59fd2ad04f9ae9910c53ed6212cfda90ccdf045bad4fc2ad388f";
static const char *const kAudioGpuEngineSha = "6c01ed5f6a6a6add1d15978ed91f4e229f0f10bbaa7f4a7eb1dd98f7ad8a4564";
#endif

static string audio_dir(const string &data_dir, bool gpu) { return data_dir + "/audio/engine" + (gpu ? "-gpu" : ""); }

string audio_engine(const string &data_dir, bool gpu) {
  string p = audio_dir(data_dir, gpu) + "/audiocpp_cli";
  if (file_exists(p)) return p;
  return gpu ? "" : find_program("audiocpp_cli");
}

string install_audio_engine(const string &data_dir, const string &tgz, bool gpu) {
  string sum = find_program("sha256sum"), tar = find_program("tar"), out;
  std::error_code ec;
  if (sum.empty() || capture({sum, tgz}, out) != 0 || out.compare(0, 64, gpu ? kAudioGpuEngineSha : kAudioEngineSha) != 0) {
    fs::remove(tgz, ec);
    return "The audio engine download did not match the expected file, so it was removed.";
  }
  string d = audio_dir(data_dir, gpu), tmp = d + ".new";
  fs::remove_all(tmp, ec);
  fs::create_directories(tmp, ec);
  out.clear();
#ifdef _WIN32
  int rc = tar.empty() ? -1 : capture({tar, "-xf", tgz, "-C", tmp}, out);
#else
  int rc = tar.empty() ? -1 : capture({tar, "-xzf", tgz, "-C", tmp, "--no-same-owner"}, out);
#endif
  fs::remove(tgz, ec);
  if (rc != 0) {
    fs::remove_all(tmp, ec);
    return "Could not unpack the audio engine.";
  }
  for (const char *x : {"audiocpp_server", "audiocpp_gguf", "tools"}) fs::remove_all(tmp + "/" + x, ec);
  out.clear();
  capture({tmp + "/audiocpp_cli", "--version"}, out);
  if (out.find("audio.cpp") == string::npos) {
    fs::remove_all(tmp, ec);
#ifdef _WIN32
    return "The audio engine cannot run on this system.";
#else
    return "The audio engine cannot run on this system. It needs Linux Mint 22, Ubuntu 24.04 or newer, or audiocpp_cli on your PATH.";
#endif
  }
  fs::remove_all(d, ec);
  fs::rename(tmp, d, ec);
  return ec ? "Could not install the audio engine." : "";
}

std::vector<string> audio_models(const string &data_dir) { return ggufs(data_dir + "/audio"); }

string audio_kind(const string &model) {
  string n = lower(base_name(model));
  if (has(n, "sfx") || has(n, "soundeffect") || has(n, "sound-effect") || has(n, "foley") || has(n, "audiogen")) return "sfx";
  if (has(n, "music") || has(n, "ace-step") || has(n, "acestep") || has(n, "ace_step") || has(n, "yue") || has(n, "heartmula") || has(n, "magenta"))
    return "music";
  return "";
}

string generate_audio(const string &engine, const string &model, const string &prompt, int seconds, const string &out,
                      int threads, bool gpu, std::atomic<int> *pid) {
  string text = prompt;
  for (char &c : text)
    if (c == '|') c = ',';  // Stable Audio treats | as a batch separator
  string log;
  int rc = capture({engine, "--task", "gen", "--model", model, "--backend", gpu ? "vulkan" : "cpu", "--threads",
                    std::to_string(threads_for(threads)), "--text", text, "--duration-seconds", std::to_string(seconds),
                    "--out", out},
                   log, pid);
  if (rc == 0 && file_exists(out)) return "";
  string why = trim(log);
  size_t nl = why.rfind('\n');
  if (nl != string::npos) why = trim(why.substr(nl + 1));
  return "Audio generation failed." + (why.empty() ? "" : " " + why.substr(0, 200));
}

string audio_request(const string &text, bool &music) {
  music = false;
  string q = request_for(text, {"generate a sound effect of ", "create a sound effect of ", "make a sound effect of ",
                                "generate a sound effect for ", "create a sound effect for ", "make a sound effect for ",
                                "generate a sound effect: ", "make a sound effect: ", "create a sound effect: ",
                                "generate a sound of ", "make a sound of ", "create a sound of ", "generate the sound of ",
                                "make the sound of ", "generate an audio clip of ", "generate audio of ", "make me a sound effect of "});
  if (!q.empty()) return q;
  q = request_for(text, {"generate music: ", "generate music like ", "generate some music: ", "generate some music like ",
                         "create music: ", "make music: ", "generate a song: ", "generate a song like ", "make a song: ",
                         "generate a music track: ", "generate a music track like ", "generate background music: ",
                         "generate background music for ", "make background music for ", "create background music for ",
                         "generate music for ", "create music for ", "make music for ", "generate a soundtrack for ",
                         "generate some music for ", "generate a tune: ", "generate music about "});
  if (q.empty()) {
    // "generate some calm piano music"
    string l = lower(trim(text));
    while (!l.empty() && string(".?!").find(l.back()) != string::npos) l.pop_back();
    for (const char *p : {"please ", "can you ", "could you "})
      if (l.rfind(p, 0) == 0) l.erase(0, string(p).size());
    for (const char *v : {"generate "}) {
      string k = v;
      if (l.rfind(k, 0) != 0 || l.size() > 120) continue;
      string r = l.substr(k.size());
      for (const char *a : {"me ", "some ", "a ", "an "})
        if (r.rfind(a, 0) == 0) r.erase(0, string(a).size());
      for (const char *end : {" music", " song", " soundtrack", " beat", " tune", " melody"}) {
        string e = end;
        if (r.size() > e.size() && r.compare(r.size() - e.size(), e.size(), e) == 0 && r.find(" file") == string::npos &&
            r.find("playlist") == string::npos && r.find("list") == string::npos && r.find("folder") == string::npos &&
            r.find("lyrics") == string::npos && r.find('/') == string::npos) {
          music = true;
          return r;
        }
      }
    }
    return "";
  }
  music = true;
  return q;
}
