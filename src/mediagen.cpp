#include "mediagen.h"

#include "models.h"
#include "store.h"

#include <algorithm>
#include <cstdio>
#include <cstdlib>
#include <initializer_list>
#include <filesystem>
#include <thread>

namespace fs = std::filesystem;
using std::string;

const char *const kVideoEncoderUrl = "https://huggingface.co/city96/umt5-xxl-encoder-gguf/resolve/main/umt5-xxl-encoder-Q3_K_S.gguf";
#define TAE "https://raw.githubusercontent.com/madebyollin/taehv/9055eee0391548d1787938d040a161cbe396bf98/safetensors/"

static bool has(const string &s, const char *k) { return s.find(k) != string::npos; }

static bool wan22_5b(const string &model) {
  string n = lower(base_name(model));
  return has(n, "ti2v") || (has(n, "2.2") && has(n, "5b")) || has(n, "2_2_5b");
}

const char *video_decoder_url(const string &model) { return wan22_5b(model) ? TAE "taew2_2.safetensors" : TAE "taew2_1.safetensors"; }

static std::vector<string> ggufs(const string &dir) {
  std::vector<string> v;
  std::error_code ec;
  for (fs::directory_iterator it(dir, ec), end; !ec && it != end; it.increment(ec))
    if (lower(it->path().extension().string()) == ".gguf") v.push_back(it->path().string());
  std::sort(v.begin(), v.end());
  return v;
}

std::vector<string> video_models(const string &data_dir) { return ggufs(data_dir + "/video"); }
string video_encoder(const string &data_dir) { return data_dir + "/video/parts/umt5-xxl-encoder.gguf"; }
string video_decoder(const string &data_dir, const string &model) {
  return data_dir + "/video/parts/" + (wan22_5b(model) ? "taew2_2.safetensors" : "taew2_1.safetensors");
}

std::vector<std::pair<string, string>> video_parts(const string &data_dir, const string &model) {
  std::vector<std::pair<string, string>> v;
  string e = video_encoder(data_dir), d = video_decoder(data_dir, model);
  if (!file_exists(e)) v.push_back({kVideoEncoderUrl, e});
  if (!file_exists(d)) v.push_back({video_decoder_url(model), d});
  return v;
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
      if (s != string::npos) p.steps = std::atoi(l.c_str() + s + 6);
      continue;
    }
    if (has(l, "sample completed") || has(l, "sampling completed")) {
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
      p.step = a, p.steps = b, p.sample_ms = (long long)ms;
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

string generate_video(const string &engine, const string &data_dir, const string &model, const string &prompt,
                      const string &out, int threads, std::atomic<int> *pid, GenProgress &progress) {
  string n = lower(base_name(model));
  bool big = wan22_5b(model);
  std::vector<string> a = {engine, "-M", "vid_gen", "--diffusion-model", model, "--tae", video_decoder(data_dir, model),
                           "--t5xxl", video_encoder(data_dir), "-p", prompt, "-o", out,
                           "-W", big ? "384" : "320", "-H", big ? "256" : "192", "--video-frames", "17", "--fps", "8",
                           "-s", "-1", "-t", std::to_string(threads_for(threads))};
  std::vector<string> s;
  if (has(n, "fastwan")) s = {"--sampling-method", "lcm", "--steps", "3", "--cfg-scale", "1", "--sigmas", "1,0.757,0.522,0"};
  else if (has(n, "distill") || has(n, "causvid") || has(n, "self-forcing") || has(n, "turbo") || has(n, "lightning") || has(n, "4step"))
    s = {"--sampling-method", "euler", "--steps", "4", "--cfg-scale", "1", "--flow-shift", "7"};
  else s = {"--sampling-method", "euler", "--steps", "12", "--cfg-scale", "6", "--flow-shift", "3"};
  a.insert(a.end(), s.begin(), s.end());
  string log, pending;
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

string video_request(const string &text) {
  return request_for(text, {"generate a video of ", "create a video of ", "make a video of ", "generate video of ",
                            "make me a video of ", "generate a short video of ", "create a short video of ",
                            "make a short video of ", "generate an animation of ", "create an animation of ",
                            "make an animation of ", "generate a clip of ", "make a clip of "});
}
