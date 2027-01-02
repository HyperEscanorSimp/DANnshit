#include "vision.h"

#include "json.h"
#include "models.h"
#include "store.h"

#include <algorithm>
#include <cctype>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <sstream>

namespace fs = std::filesystem;
using json = common_json;
using std::string;

const char *const kVisionModelUrl =
    "https://huggingface.co/LiquidAI/LFM3-VL-2B-GGUF/resolve/main/LFM3-VL-2B-QAD-Q4_0.gguf";
const char *const kVisionProjUrl =
    "https://huggingface.co/LiquidAI/LFM3-VL-2B-GGUF/resolve/main/mmproj-LFM3-VL-2B-Q8_0.gguf";

static std::vector<VisionType> builtin_types() {
  const string box =
      "Find {target} in this screenshot. Answer only with its bounding box as [x1, y1, x2, y2], using coordinates "
      "from 0 to 1000.";
  return {
      {"lfm3-vl", "lfm3-vl", box, "1000"},
      {"qwen3-vl", "qwen3", box, "1000"},
      {"qwen2.5-vl", "qwen2.5-vl",
       "Find {target} in this screenshot. Answer only with its bounding box as [x1, y1, x2, y2] in pixels of this "
       "{width}x{height} image.",
       "pixels"},
      {"generic", "", box, "1000"},
  };
}

bool is_mmproj(const string &path) { return lower(base_name(path)).find("mmproj") != string::npos; }

string Vision::dir() const { return data_dir + "/vision"; }

void Vision::load(const string &config, const string &data) {
  config_dir = config;
  data_dir = data;
  types = builtin_types();
  std::ifstream f(config_dir + "/vision.json");
  if (!f) return;
  std::stringstream ss;
  ss << f.rdbuf();
  try {
    json j = json::parse(ss.str());
    if (!j.is_object()) return;
    model = j.value("model", "");
    mmproj = j.value("mmproj", "");
    type = j.value("type", "");
    if (j.contains("types") && j.at("types").is_array())
      for (const json &e : j.at("types")) {
        VisionType t;
        t.name = e.value("name", "");
        t.match = e.value("match", "");
        t.prompt = e.value("prompt", "");
        t.coords = e.value("coords", "1000");
        t.think = e.value("think", false);
        if (check_type(t).empty()) add_type(t);
      }
  } catch (const std::exception &) {
  }
  if (!type.empty() && !find_type(type)) type.clear();
}

void Vision::save() const {
  json list = json::array();
  for (auto &t : types)
    if (t.custom)
      list.push_back(json::object(
          {{"name", t.name}, {"match", t.match}, {"prompt", t.prompt}, {"coords", t.coords}, {"think", t.think}}));
  json j = json::object({{"model", model}, {"mmproj", mmproj}, {"type", type}, {"types", list}});
  string p = config_dir + "/vision.json";
  std::ofstream(p + ".tmp", std::ios::trunc) << j.dump_safe(2) << "\n";
  std::rename((p + ".tmp").c_str(), p.c_str());
}

std::vector<VisionModel> Vision::list() const {
  std::vector<VisionModel> out;
  auto scan = [&](const string &d) {
    std::vector<string> models, projs;
    std::error_code ec;
    for (fs::directory_iterator it(d, ec), end; !ec && it != end; it.increment(ec)) {
      string p = it->path().string();
      if (lower(it->path().extension().string()) != ".gguf" || !file_exists(p)) continue;
      (is_mmproj(p) ? projs : models).push_back(real_path(p));
    }
    if (projs.empty()) return;
    std::sort(models.begin(), models.end());
    std::sort(projs.begin(), projs.end());
    for (auto &m : models) {
      string best = projs.front();
      string stem = lower(base_name(m));
      stem = stem.substr(0, stem.find_first_of("-_.", 4));
      for (auto &p : projs)
        if (lower(base_name(p)).find(stem) != string::npos) {
          best = p;
          break;
        }
      bool seen = false;
      for (auto &o : out) seen |= o.path == m;
      if (!seen) out.push_back({m, best});
    }
  };
  scan(dir());
  std::error_code ec;
  std::vector<string> subs;
  for (fs::directory_iterator it(dir(), ec), end; !ec && it != end; it.increment(ec))
    if (it->is_directory(ec)) subs.push_back(it->path().string());
  std::sort(subs.begin(), subs.end());
  for (auto &s : subs) scan(s);
  if (!model.empty() && !mmproj.empty() && file_exists(model) && file_exists(mmproj)) {
    bool seen = false;
    for (auto &o : out) seen |= o.path == model;
    if (!seen) out.insert(out.begin(), {model, mmproj});
  }
  return out;
}

const VisionType *Vision::find_type(const string &name) const {
  string n = lower(trim(name));
  for (auto &t : types)
    if (t.name == n) return &t;
  return nullptr;
}

const VisionType &Vision::current_type() const {
  if (!type.empty())
    if (const VisionType *t = find_type(type)) return *t;
  string f = lower(base_name(model));
  const VisionType *generic = &types.front();
  for (int pass = 0; pass < 2; pass++)
    for (auto &t : types) {
      if (t.custom != (pass == 0)) continue;
      if (t.match.empty()) {
        if (!t.custom) generic = &t;
        continue;
      }
      if (f.find(t.match) != string::npos) return t;
    }
  return *generic;
}

string Vision::check_type(VisionType &t) const {
  string n;
  for (unsigned char c : lower(trim(t.name))) {
    if (std::isalnum(c) || c == '.' || c == '_') n += (char)c;
    else if ((c == '-' || c == ' ') && !n.empty() && n.back() != '-') n += '-';
  }
  t.name = n;
  if (t.name.empty() || t.name.size() > 40) return "A vision model type needs a short name.";
  if (const VisionType *old = find_type(t.name))
    if (!old->custom) return "The built-in type " + t.name + " cannot be replaced.";
  t.match = lower(trim(t.match));
  if (t.match.empty()) t.match = t.name;
  if (t.match.size() > 60) return "The file name match is too long.";
  t.prompt = trim(t.prompt);
  if (t.prompt.empty() || t.prompt.size() > 600) return "The prompt for a vision model type must be 1 to 600 characters.";
  if (t.prompt.find("{target}") == string::npos) t.prompt += " Target: {target}";
  string c = lower(trim(t.coords));
  if (c.empty() || c == "1000" || c == "0-1000" || c == "0 to 1000") t.coords = "1000";
  else if (c == "1" || c == "0-1" || c == "0 to 1" || c == "normalized" || c == "fraction") t.coords = "1";
  else if (c == "pixels" || c == "pixel" || c == "px" || c == "absolute") t.coords = "pixels";
  else return "Coordinates must be 1000, 1 or pixels.";
  t.custom = true;
  return "";
}

void Vision::add_type(const VisionType &t) {
  for (auto &o : types)
    if (o.name == t.name) {
      o = t;
      return;
    }
  types.push_back(t);
}

bool Vision::remove_type(const string &name) {
  string n = lower(trim(name));
  for (size_t i = 0; i < types.size(); i++)
    if (types[i].custom && types[i].name == n) {
      types.erase(types.begin() + i);
      if (type == n) type.clear();
      return true;
    }
  return false;
}

static void replace_all(string &s, const string &a, const string &b) {
  for (size_t i = s.find(a); i != string::npos; i = s.find(a, i + b.size())) s.replace(i, a.size(), b);
}

string vision_prompt(const VisionType &t, const string &target, int w, int h) {
  string p = t.prompt;
  replace_all(p, "{width}", std::to_string(w));
  replace_all(p, "{height}", std::to_string(h));
  replace_all(p, "{target}", target);
  return p;
}

bool parse_point(const string &answer, const VisionType &t, int w, int h, double &x, double &y) {
  string a = answer;
  size_t th = a.rfind("</think>");
  if (th != string::npos) a = a.substr(th + 8);
  else if (a.find("<think>") != string::npos) return false;
  // Read the first run of numbers, preferring one inside brackets.
  size_t from = a.find_first_of("[(");
  auto numbers = [&](size_t s) {
    std::vector<double> v;
    size_t i = s;
    while (i < a.size() && v.size() < 4) {
      char c = a[i];
      bool start = std::isdigit((unsigned char)c) || (c == '.' && i + 1 < a.size() && std::isdigit((unsigned char)a[i + 1]));
      if (start && (i == 0 || !std::isalpha((unsigned char)a[i - 1]))) {
        char *e;
        double d = std::strtod(a.c_str() + i, &e);
        v.push_back(d);
        i = e - a.c_str();
        continue;
      }
      if (!v.empty() && (c == ']' || c == ')' || c == '\n')) break;
      i++;
    }
    return v;
  };
  std::vector<double> v = from == string::npos ? std::vector<double>() : numbers(from);
  if (v.size() < 2) v = numbers(0);
  if (v.size() < 2) return false;
  double px = v[0], py = v[1];
  if (v.size() == 4) px = (v[0] + v[2]) / 2, py = (v[1] + v[3]) / 2;
  double sx = 1000, sy = 1000;
  if (t.coords == "1") sx = sy = 1;
  else if (t.coords == "pixels") sx = w, sy = h;
  x = px / sx, y = py / sy;
  if (!std::isfinite(x) || !std::isfinite(y) || x < 0 || y < 0 || x > 1 || y > 1) return false;
  return true;
}

Image shrink(const Image &img, int side) {
  int big = std::max(img.w, img.h);
  if (big <= side || img.w <= 0 || img.h <= 0) return img;
  Image o;
  o.w = std::max(1, img.w * side / big);
  o.h = std::max(1, img.h * side / big);
  o.rgb.resize((size_t)o.w * o.h * 3);
  for (int y = 0; y < o.h; y++) {
    int y0 = y * img.h / o.h, y1 = std::max(y0 + 1, (y + 1) * img.h / o.h);
    for (int x = 0; x < o.w; x++) {
      int x0 = x * img.w / o.w, x1 = std::max(x0 + 1, (x + 1) * img.w / o.w);
      unsigned sum[3] = {0, 0, 0};
      for (int j = y0; j < y1; j++)
        for (int i = x0; i < x1; i++)
          for (int c = 0; c < 3; c++) sum[c] += img.rgb[((size_t)j * img.w + i) * 3 + c];
      unsigned n = (y1 - y0) * (x1 - x0);
      for (int c = 0; c < 3; c++) o.rgb[((size_t)y * o.w + x) * 3 + c] = (unsigned char)(sum[c] / n);
    }
  }
  return o;
}

static string words_of(const string &s) {
  string o = " ";
  for (unsigned char c : lower(s)) {
    if (std::isalnum(c)) o += (char)c;
    else if (o.back() != ' ') o += ' ';
  }
  if (o.back() != ' ') o += ' ';
  return o;
}

bool asks_click(const string &text) {
  string w = words_of(text);
  for (const char *k : {" click ", " clicks ", " clicking ", " doubleclick ", " rightclick ", " tap ", " press the ",
                        " mouse "})
    if (w.find(k) != string::npos) return true;
  return false;
}

bool asks_vision(const string &text) {
  string w = words_of(text);
  for (const char *k : {" vision ", " visual model", " vlm ", " mmproj ", " vl "})
    if (w.find(k) != string::npos) return true;
  return false;
}

bool asks_screen(const string &text) {
  if (text.size() > 400) return false;
  string w = words_of(text);
  for (const char *k : {" don t ", " do not ", " never ", " how to take ", " how do i take ", " how can i take ", " how do you take ",
                        " how to capture ", " how do i capture ", " how can i capture ", " how do you capture ", " way to take ", " ways to take ",
                        " how to record ", " how do i record ", " how can i record ", " how to share ", " how do i share ", " how can i share ",
                        " the phrase ", " the sentence ", " the term ",
                        " screen settings ", " screen resolution ", " screen recording ", " screen sharing "})
    if (w.find(k) != string::npos) return false;
  if (w.find(" what game am i playing ") != string::npos) return true;
  if (w.find(" take a screenshot ") != string::npos || w.find(" capture a screenshot ") != string::npos) return true;
  bool screen = false;
  for (const char *k : {" my screen ", " the screen ", " this screen ", " current screen ", " on screen ", " onscreen ",
                        " this screenshot ", " the screenshot ", " my screenshot "})
    if (w.find(k) != string::npos) screen = true;
  if (!screen) return false;
  for (const char *k : {" look ", " see ", " read ", " describe ", " explain ", " help ", " what ", " where ", " which ",
                        " why ", " how ", " identify ", " check ", " tell ", " capture ", " take ", " give ", " show ", " suggest ", " search "})
    if (w.find(k) != string::npos) return true;
  return false;
}
