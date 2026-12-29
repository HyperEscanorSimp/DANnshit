#include "upgrade.h"

#include "json.h"
#include "mediagen.h"
#include "store.h"
#include "voice.h"

#include "gguf.h"
#include "llama.h"

#include <algorithm>
#include <cctype>
#include <cmath>
#include <cstdlib>
#include <map>
#include <set>
#include <thread>

using std::string;
using json = common_json;

static bool in(const string &w, std::initializer_list<const char *> list) {
  for (const char *x : list)
    if (w == x) return true;
  return false;
}

static bool digits(const string &s) { return !s.empty() && s.find_first_not_of("0123456789") == string::npos; }

static bool number(const string &s) {
  if (s.empty() || !std::isdigit((unsigned char)s[0]) || s.back() == '.') return false;
  int dots = 0;
  for (unsigned char c : s) {
    if (c == '.') dots++;
    else if (!std::isdigit(c)) return false;
  }
  return dots <= 1;
}

static std::vector<int> parse_version(const string &s) {
  std::vector<int> v;
  size_t i = 0;
  while (i <= s.size()) {
    size_t e = s.find('.', i);
    if (e == string::npos) e = s.size();
    v.push_back(std::atoi(s.substr(i, e - i).c_str()));
    i = e + 1;
  }
  while (v.size() > 1 && v.back() == 0) v.pop_back();
  return v;
}

// Billions of parameters in a token such as "1.7b", "350m" or "e2b".
static double size_of(const string &t) {
  string s = t;
  if (s.size() > 2 && s[0] == 'e' && std::isdigit((unsigned char)s[1])) s.erase(0, 1);
  if (s.size() < 2 || !number(s.substr(0, s.size() - 1))) return 0;
  double n = std::atof(s.c_str());
  switch (s.back()) {
    case 'b': return n;
    case 'm': return n / 1000;
    case 't': return n * 1000;
  }
  return 0;
}

static bool filler(const string &t) {
  if (in(t, {"instruct", "it", "chat", "gguf", "qat", "qad", "ud", "hf", "model", "i1", "imatrix", "pruned", "emaonly", "fp16", "f16",
             "bf16", "f32", "mxfp4", "nvfp4", "k", "s", "m", "l", "xs", "xxs", "xl", "nl", "0", "1", "2", "3", "4", "5", "6", "8", "mini",
             "small", "medium", "large", "nano", "micro", "tiny", "t2v", "ti2v", "lownoise", "cfg", "fullattn", "moe", "scout",
             "maverick", "comfy", "v"}))
    return true;
  if (digits(t) && t.size() >= 3) return true;  // release dates such as 2507
  if (t.size() > 1 && (t[0] == 'q' || t.rfind("iq", 0) == 0 || t.rfind("tq", 0) == 0)) {
    size_t i = t.find('q') + 1;
    if (i < t.size() && std::isdigit((unsigned char)t[i])) return true;
  }
  if (t.size() > 2 && t[0] == 'a' && size_of(t.substr(1)) > 0) return true;
  if (t.size() > 1 && (t.back() == 'e' || t.back() == 'k' || t.back() == 'p') && number(t.substr(0, t.size() - 1))) return true;
  if (t.size() > 4 && t.compare(t.size() - 4, 4, "step") == 0 && digits(t.substr(0, t.size() - 4))) return true;
  return false;
}

string ModelFamily::text() const {
  if (name == "sdturbo") return version.size() && version[0] > 1 ? "SDXL-Turbo" : "SD-Turbo";
  string o = label;
  for (size_t i = 0; i < version.size(); i++) o += (i ? "." : " ") + std::to_string(version[i]);
  return o;
}

ModelFamily model_family(const string &model) {
  ModelFamily f;
  string raw = base_name(model);
  string l = lower(raw);
  if (l.size() > 5 && l.compare(l.size() - 5, 5, ".gguf") == 0) raw.resize(raw.size() - 5), l.resize(l.size() - 5);
  // Drop a publisher prefix such as "xai-org_".
  size_t us = l.find('_');
  if (us != string::npos && us > 0) {
    string pre = l.substr(0, us);
    if (in(pre, {"xai-org", "google", "meta-llama", "qwen", "liquidai", "microsoft", "mistralai", "huggingfacetb", "ibm-granite",
                 "deepseek-ai", "nvidia", "openai", "allenai", "tiiuae", "zai-org", "moonshotai"}))
      raw.erase(0, us + 1), l.erase(0, us + 1);
  }
  for (const char *p : {"meta-", "meta "})
    if (l.rfind(p, 0) == 0 && l.compare(5, 5, "llama") == 0) raw.erase(0, 5), l.erase(0, 5);

  for (size_t i = 1; i + 1 < l.size(); i++)
    if (l[i] == '.' && !(std::isdigit((unsigned char)l[i - 1]) && std::isdigit((unsigned char)l[i + 1]))) l[i] = raw[i] = '-';

  struct Tok {
    string t, orig;
  };
  std::vector<Tok> toks;
  for (size_t i = 0; i < l.size();) {
    while (i < l.size() && (l[i] == '-' || l[i] == '_' || l[i] == ' ')) i++;
    size_t e = i;
    while (e < l.size() && l[e] != '-' && l[e] != '_' && l[e] != ' ') e++;
    if (e > i) toks.push_back({l.substr(i, e - i), raw.substr(i, e - i)});
    i = e;
  }
  if (toks.empty()) return f;

  // Known families with irregular names.
  string sq;
  for (unsigned char c : l)
    if (std::isalnum(c) || c == '.') sq += (char)c;
  auto starts = [&](const char *p) { return sq.rfind(p, 0) == 0; };
  auto set = [&](const char *n, const char *lab, std::vector<int> v) { f.name = n, f.label = lab, f.version = v; };
  if (starts("sdxs")) return set("sdxs", "SDXS", {1}), f;
  if (starts("sdxlturbo")) return set("sdturbo", "SD-Turbo", {2}), f;
  if (starts("sdturbo")) return set("sdturbo", "SD-Turbo", {1}), f;
  if (starts("stablediffusion")) {
    set("stablediffusion", "Stable Diffusion", {1});
    for (size_t i = 2; i < toks.size(); i++) {
      string t = toks[i].t;
      if (t.size() > 1 && t[0] == 'v' && number(t.substr(1))) {
        if (t.find('.') == string::npos && i + 1 < toks.size() && digits(toks[i + 1].t) && toks[i + 1].t.size() == 1) t += "." + toks[i + 1].t;
        f.version = parse_version(t.substr(1));
        break;
      }
    }
    return f;
  }
  if (starts("fastwan")) toks[0].t.erase(0, 4), toks[0].orig.erase(0, 4);
  if (starts("ltx")) {
    set("ltx", "LTX", {1});
    for (auto &t : toks)
      if (number(t.t)) {
        f.version = parse_version(t.t);
        break;
      }
    return f;
  }
  if (starts("hunyuanvideo") || starts("hyvideo")) {
    set("hunyuanvideo", "HunyuanVideo", {1});
    for (auto &t : toks)
      if (number(t.t)) {
        f.version = parse_version(t.t);
        break;
      }
    return f;
  }

  size_t at = toks.size();
  std::vector<string> extra;
  for (size_t i = 0; i < toks.size() && at == toks.size(); i++) {
    const string &t = toks[i].t;
    if (size_of(t) > 0) continue;
    if (i > 0 && number(t) && t.size() <= 4) {
      f.version = parse_version(t), at = i;
      break;
    }
    if (i > 0 && t.size() > 1 && t[0] == 'v' && number(t.substr(1))) {
      f.version = parse_version(t.substr(1)), at = i;
      break;
    }
    // A name joined to its version, such as qwen3.5 or qwen3vl.
    size_t d = t.find_first_of("0123456789");
    if (i == 0 && d != string::npos && d > 0) {
      size_t e = d;
      while (e < t.size() && (std::isdigit((unsigned char)t[e]) || t[e] == '.')) e++;
      string num = t.substr(d, e - d), tail = t.substr(e);
      if (!number(num) || num.size() > 4) continue;
      if (!tail.empty() && !in(tail, {"vl", "n", "b", "m"})) continue;
      if (tail == "b" || tail == "m") continue;
      f.version = parse_version(num);
      f.name = t.substr(0, d), f.label = toks[i].orig.substr(0, d);
      if (!tail.empty()) extra.push_back(tail);
      at = i;
    }
  }
  if (f.name.empty()) {
    f.name = toks[0].t, f.label = toks[0].orig;
    if (at != toks.size()) {
      // Two-word families such as stable-audio-3 or ace-step1.5.
      for (size_t i = 1; i < at; i++) {
        const string &t = toks[i].t;
        if (filler(t) || size_of(t) > 0) continue;
        if (i == 1 && in(t, {"audio", "step", "image", "video", "oss", "speech", "tts", "asr", "voice", "lm"})) f.name += "-" + t, f.label += "-" + toks[i].orig;
        else extra.push_back(t);
      }
    }
  }
  if (f.version.empty()) {
    f.version = {1};
    if (toks.size() > 1 && in(toks[1].t, {"audio", "step", "image", "video", "oss", "speech", "tts", "asr", "voice", "lm"}))
      f.name += "-" + toks[1].t, f.label += "-" + toks[1].orig, at = 1;
    else at = 0;
  }
  for (size_t i = at + 1; i < toks.size(); i++) {
    const string &t = toks[i].t;
    double p = size_of(t);
    if (p > 0) {
      if (f.params == 0) f.params = p;
      continue;
    }
    if (filler(t) || number(t)) continue;
    if (f.name == "wan" && in(t, {"distill", "distilled"})) continue;
    if (f.name == "stable-audio" && in(t, {"sfx", "music"})) continue;
    if (t.size() > 1 && t[0] == 'v' && number(t.substr(1))) continue;
    extra.push_back(t);
  }
  for (size_t i = 1; i < at && i < toks.size(); i++)
    if (f.params == 0 && size_of(toks[i].t) > 0) f.params = size_of(toks[i].t);
  std::sort(extra.begin(), extra.end());
  extra.erase(std::unique(extra.begin(), extra.end()), extra.end());
  for (auto &x : extra) f.variant += (f.variant.empty() ? "" : "-") + x;
  return f;
}

static bool later(const std::vector<int> &a, const std::vector<int> &b) {
  for (size_t i = 0; i < std::max(a.size(), b.size()); i++) {
    int x = i < a.size() ? a[i] : 0, y = i < b.size() ? b[i] : 0;
    if (x != y) return x > y;
  }
  return false;
}

bool newer_in_family(const ModelFamily &a, const ModelFamily &b) {
  return !a.name.empty() && a.name == b.name && a.variant == b.variant && later(b.version, a.version);
}

string gguf_name(const string &model) {
  gguf_init_params p{true, nullptr};
  gguf_context *g = gguf_init_from_file(model.c_str(), p);
  if (!g) return "";
  string o;
  for (const char *k : {"general.name", "general.basename"}) {
    int64_t i = gguf_find_key(g, k);
    if (i >= 0 && gguf_get_kv_type(g, i) == GGUF_TYPE_STRING) {
      o = gguf_get_val_str(g, i);
      break;
    }
  }
  gguf_free(g);
  return o;
}

static string str(const json &j, const char *k) { return j.is_object() && j.contains(k) && j.at(k).is_string() ? j.at(k).get<string>() : ""; }

static json fetch(const string &url) {
  string out;
  if (fetch_url(url, 15, out)) return json();
  return json::parse_no_throw(out);
}

// The best quantization of a repository that fits comfortably in `budget`.
static int fitting(const std::vector<RepoFile> &files, const Specs &s, int64_t budget) {
  std::vector<RepoFile> ok;
  std::vector<int> idx;
  for (size_t i = 0; i < files.size(); i++) {
    string n = lower(base_name(files[i].path));
    if (files[i].size > budget) continue;
    bool low = false;
    for (const char *q : {"q1", "q2", "iq1", "iq2", "tq1", "tq2", "f32", "dflash", "dspark"})
      if (n.find(q) != string::npos) low = true;
    if (low) continue;
    ok.push_back(files[i]), idx.push_back((int)i);
  }
  Specs roomy = s;
  roomy.cpus = 1000, roomy.avx2 = true;
  string why;
  int i = best_gguf(ok, roomy, why);
  return i < 0 ? -1 : idx[i];
}

struct Repo {
  string id, base, owner, pipe;
  ModelFamily fam;
  int rank = 0;
};

UpgradeSearch find_upgrades(const string &kind, const string &current, const ModelFamily &family, const Specs &s,
                            const std::vector<Upgrade> &known, const std::atomic<bool> &cancel) {
  UpgradeSearch out;
  const auto &ladder = kind == "vision" ? vision_ladder() : kind == "voice" ? voice_ladder() : kind == "image" ? image_ladder()
                       : kind == "video" ? video_ladder() : kind == "audio" ? audio_ladder() : chat_ladder();
  int64_t budget = ladder_budget(ladder, s);
  std::vector<int> top;
  auto seen = [&](const ModelFamily &f) {
    if (top.empty() || later(f.version, top)) top = f.version, out.newest = f.text();
  };
  auto same = [&](const ModelFamily &f) {
    if (newer_in_family(family, f)) return true;
    // Newer general models of a vision family often read images too.
    return kind == "vision" && family.variant == "vl" && f.name == family.name && f.variant.empty() && later(f.version, family.version);
  };
  std::set<string> have;
  auto key = [](const ModelFamily &f) { return f.text() + "|" + f.variant + "|" + std::to_string((int)(f.params * 1000)); };
  auto add = [&](Upgrade u) {
    if (u.bytes <= 0 || u.bytes > budget) return;
    if (kind == "video" && !video_problem(u.name).empty()) return;
    if (kind == "voice" && ((voice_listens(current) && !voice_listens(u.name)) || (voice_speaks(current) && !voice_speaks(u.name)))) return;
    if (kind == "audio") {
      string a = audio_kind(current), b = audio_kind(u.name);
      if (!a.empty() && !b.empty() && a != b) return;
    }
    string k = lower(key(u.family));
    if (!have.insert(k).second) return;
    out.found.push_back(std::move(u));
  };

  for (Upgrade u : known) {
    u.family = model_family(u.name);
    if (!same(u.family)) continue;
    seen(u.family);
    add(u);
  }

  if (kind == "audio") {
    string err;
    auto files = hf_list("audio-cpp/audio.cpp-gguf", err);
    if (!err.empty()) out.error = err;
    std::map<string, std::vector<RepoFile>> groups;
    for (auto &f : files) {
      size_t sl = f.path.find('/');
      if (sl != string::npos) groups[f.path.substr(0, sl)].push_back(f);
    }
    for (auto &g : groups) {
      ModelFamily f = model_family(g.first);
      if (!same(f)) continue;
      seen(f);
      int i = fitting(g.second, s, budget);
      if (i < 0) continue;
      Upgrade u;
      u.name = base_name(g.second[i].path), u.url = hf_file_url("audio-cpp/audio.cpp-gguf", g.second[i].path);
      u.bytes = g.second[i].size, u.family = f;
      add(u);
    }
  } else if (kind == "text" || kind == "vision" || kind == "voice") {
    string q;
    for (unsigned char c : family.label.substr(0, family.label.find('-')))
      if (std::isalnum(c)) q += (char)c;
    std::vector<string> authors = {"unsloth", "ggml-org", "lmstudio-community", "bartowski"};
    static const std::map<string, string> homes = {{"lfm", "LiquidAI"}, {"qwen", "Qwen"}, {"gemma", "google"}, {"granite", "ibm-granite"},
                                                   {"mistral", "mistralai"}, {"ministral", "mistralai"}, {"olmo", "allenai"}, {"smollm", "HuggingFaceTB"}};
    auto h = homes.find(family.name);
    if (h != homes.end()) authors.insert(authors.begin(), h->second);
    authors.push_back("");
    std::vector<json> res(authors.size());
    std::vector<std::thread> th;
    for (size_t i = 0; i < authors.size(); i++)
      th.emplace_back([&, i] {
        string url = "https://huggingface.co/api/models?search=" + q + "&filter=gguf&direction=-1&limit=" +
                     (authors[i].empty() ? "100&sort=downloads" : "150&sort=createdAt&author=" + authors[i]);
        res[i] = fetch(url);
      });
    for (auto &t : th) t.join();
    if (cancel) return out;
    bool any = false;
    std::vector<Repo> repos;
    std::map<string, int> owners;
    string owner;
    for (size_t i = 0; i < res.size(); i++) {
      if (!res[i].is_array()) continue;
      any = true;
      for (size_t k = 0; k < res[i].size(); k++) {
        const json &m = res[i].at(k);
        Repo r;
        r.id = str(m, "id");
        if (hf_repo_id(r.id) != r.id || r.id.empty()) continue;
        r.pipe = str(m, "pipeline_tag");
        if (m.contains("tags") && m.at("tags").is_array()) {
          const json &tags = m.at("tags");
          for (size_t t = 0; t < tags.size(); t++) {
            if (!tags.at(t).is_string()) continue;
            string tag = tags.at(t).get<string>();
            if (tag.rfind("base_model:quantized:", 0) == 0) r.base = tag.substr(21);
            else if (r.base.empty() && tag.rfind("base_model:", 0) == 0 && tag.find(':', 11) == string::npos) r.base = tag.substr(11);
          }
        }
        string repo_name = base_name(r.id);
        ModelFamily rf = model_family(repo_name);
        if (rf.name != family.name) continue;
        r.fam = r.base.empty() ? rf : model_family(r.base);
        if (r.fam.name != family.name) continue;
        if (rf.variant != r.fam.variant && !rf.variant.empty()) continue;
        if (r.fam.params == 0) r.fam.params = rf.params;
        r.owner = r.base.empty() ? r.id.substr(0, r.id.find('/')) : r.base.substr(0, r.base.find('/'));
        r.rank = (int)i;
        if (r.fam.variant == family.variant) {
          owners[r.owner] += authors[i].empty() ? 1 : 3;
          if (r.fam.version == family.version && !r.base.empty()) owners[r.owner] += 5;
        }
        repos.push_back(r);
      }
    }
    if (!any) out.error = "Could not reach Hugging Face.";
    if (owner.empty()) {
      int best = 0;
      for (auto &o : owners)
        if (o.second > best) best = o.second, owner = o.first;
    }
    std::vector<Repo> cands;
    std::set<string> bases;
    std::stable_sort(repos.begin(), repos.end(), [](const Repo &a, const Repo &b) {
    if (a.rank != b.rank) return a.rank < b.rank;
    return a.id.size() < b.id.size();
  });
    for (auto &r : repos) {
      if (r.owner != owner || !same(r.fam)) continue;
      if (kind == "text" && !r.pipe.empty() && !in(r.pipe, {"text-generation", "image-text-to-text", "any-to-any"})) continue;
      if (kind == "vision" && !r.pipe.empty() && !in(r.pipe, {"image-text-to-text", "any-to-any", "image-to-text"})) continue;
      if (kind == "vision" && r.fam.variant.empty() && r.pipe.empty()) continue;
      if (kind == "voice" && !r.pipe.empty() && !in(r.pipe, {"text-to-speech", "automatic-speech-recognition", "audio-to-audio", "any-to-any", "audio-text-to-text"})) continue;
      string b = lower(r.base.empty() ? base_name(r.id) : r.base);
      if (!bases.insert(b).second) continue;
      seen(r.fam);
      // A 3-bit file is about 0.4 bytes per parameter.
      if (r.fam.params > 0 && r.fam.params * 0.4e9 > budget) continue;
      cands.push_back(r);
    }
    std::stable_sort(cands.begin(), cands.end(), [](const Repo &a, const Repo &b) {
      if (a.fam.version != b.fam.version) return later(a.fam.version, b.fam.version);
      return a.fam.params > b.fam.params;
    });
    // Keep a few sizes of each version so an older version is still checked.
    std::vector<Repo> pick;
    std::map<std::vector<int>, int> per;
    for (auto &r : cands)
      if (per[r.fam.version]++ < 4 && pick.size() < 12) pick.push_back(r);
    for (size_t i = 0; i < pick.size() && !cancel; i += 4) {
      size_t n = std::min<size_t>(4, pick.size() - i);
      std::vector<Upgrade> got(n);
      std::vector<std::thread> ws;
      for (size_t k = 0; k < n; k++)
        ws.emplace_back([&, k] {
          const Repo &r = pick[i + k];
          json info = fetch("https://huggingface.co/api/models/" + r.id + "?expand[]=gguf");
          if (info.is_object() && info.contains("gguf") && info.at("gguf").is_object()) {
            const json &g = info.at("gguf");
            string arch = str(g, "architecture");
            static const string archs =
#include "archs.inc"
              ;
            if (!arch.empty() && archs.size() > 1 && archs.find(" " + arch + " ") == string::npos) return;
            if (g.contains("total") && g.at("total").is_number_integer() && (double)g.at("total").get<int64_t>() * 0.4 > budget) return;
          }
          string err;
          auto files = hf_list(r.id, err);
          int64_t room = budget;
          string proj;
          int64_t pb = 0;
          if (kind != "text") {
            int p = pick_projector(files);
            if (p < 0) return;
            proj = hf_file_url(r.id, files[p].path), pb = files[p].size, room -= pb;
          }
          int f = fitting(files, s, room);
          if (f < 0) return;
          Upgrade &u = got[k];
          u.name = base_name(files[f].path), u.url = hf_file_url(r.id, files[f].path), u.proj = proj;
          u.bytes = files[f].size + pb, u.family = r.fam;
        });
      for (auto &w : ws) w.join();
      for (auto &u : got)
        if (!u.url.empty()) add(u);
      if (out.found.size() >= 4) break;
    }
  }

  // Within a version, a 4-bit or better file beats a larger model squeezed into 3 bits.
  auto weak = [](const Upgrade &u) { return lower(u.name).find("q3") != string::npos; };
  std::stable_sort(out.found.begin(), out.found.end(), [&](const Upgrade &a, const Upgrade &b) {
    if (a.family.version != b.family.version) return later(a.family.version, b.family.version);
    if (weak(a) != weak(b)) return weak(b);
    if (a.family.params != b.family.params) return a.family.params > b.family.params;
    return a.bytes > b.bytes;
  });
  if (out.found.size() > 5) out.found.resize(5);
  return out;
}

// Same quality ranks as the GGUF picker: higher is closer to the original weights.
static int quant_quality(const string &path) {
  string n = lower(base_name(path));
  auto has = [&](const char *k) { return n.find(k) != string::npos; };
  if (has("f32")) return 0;
  if (has("bf16") || has("f16")) return 1;
  if (has("q8")) return 9;
  if (has("q6")) return 8;
  if (has("q5")) return 7;
  if (has("q4_k_m") || has("qad")) return 6;
  if (has("q4") || has("iq4") || has("nvfp4") || has("mxfp4")) return 5;
  if (has("q3") || has("iq3")) return 3;
  if (has("q2") || has("q1") || has("iq2") || has("iq1") || has("tq1") || has("tq2")) return 1;
  return 4;
}

static bool quant_named(const string &path) {
  string n = lower(base_name(path));
  for (const char *k : {"f32", "f16", "bf16", "q8", "q6", "q5", "q4", "q3", "q2", "q1", "iq", "tq", "nvfp4", "mxfp4"})
    if (n.find(k) != string::npos) return true;
  return false;
}

static int type_quality(int t) {
  switch (t) {
    case LLAMA_FTYPE_ALL_F32: return 0;
    case LLAMA_FTYPE_MOSTLY_F16:
    case LLAMA_FTYPE_MOSTLY_BF16: return 1;
    case LLAMA_FTYPE_MOSTLY_Q8_0: return 9;
    case LLAMA_FTYPE_MOSTLY_Q6_K: return 8;
    case LLAMA_FTYPE_MOSTLY_Q5_0:
    case LLAMA_FTYPE_MOSTLY_Q5_1:
    case LLAMA_FTYPE_MOSTLY_Q5_K_S:
    case LLAMA_FTYPE_MOSTLY_Q5_K_M: return 7;
    case LLAMA_FTYPE_MOSTLY_Q4_K_M: return 6;
    case LLAMA_FTYPE_MOSTLY_Q4_0:
    case LLAMA_FTYPE_MOSTLY_Q4_1:
    case LLAMA_FTYPE_MOSTLY_Q4_K_S:
    case LLAMA_FTYPE_MOSTLY_IQ4_NL:
    case LLAMA_FTYPE_MOSTLY_IQ4_XS:
    case LLAMA_FTYPE_MOSTLY_MXFP4_MOE:
    case LLAMA_FTYPE_MOSTLY_NVFP4: return 5;
    case LLAMA_FTYPE_MOSTLY_Q3_K_S:
    case LLAMA_FTYPE_MOSTLY_Q3_K_M:
    case LLAMA_FTYPE_MOSTLY_Q3_K_L:
    case LLAMA_FTYPE_MOSTLY_IQ3_XXS:
    case LLAMA_FTYPE_MOSTLY_IQ3_XS:
    case LLAMA_FTYPE_MOSTLY_IQ3_S:
    case LLAMA_FTYPE_MOSTLY_IQ3_M: return 3;
    case LLAMA_FTYPE_MOSTLY_Q2_K:
    case LLAMA_FTYPE_MOSTLY_Q2_K_S:
    case LLAMA_FTYPE_MOSTLY_IQ2_XXS:
    case LLAMA_FTYPE_MOSTLY_IQ2_XS:
    case LLAMA_FTYPE_MOSTLY_IQ2_S:
    case LLAMA_FTYPE_MOSTLY_IQ2_M:
    case LLAMA_FTYPE_MOSTLY_IQ1_S:
    case LLAMA_FTYPE_MOSTLY_IQ1_M:
    case LLAMA_FTYPE_MOSTLY_TQ1_0:
    case LLAMA_FTYPE_MOSTLY_TQ2_0:
    case LLAMA_FTYPE_MOSTLY_Q1_0:
    case LLAMA_FTYPE_MOSTLY_Q2_0: return 1;
    default: return -1;
  }
}

static int gguf_quality(const string &path) {
  gguf_init_params p{true, nullptr};
  gguf_context *g = gguf_init_from_file(path.c_str(), p);
  if (!g) return -1;
  int q = -1;
  int64_t i = gguf_find_key(g, "general.file_type");
  if (i >= 0) {
    gguf_type t = gguf_get_kv_type(g, i);
    if (t == GGUF_TYPE_UINT32) q = type_quality((int)gguf_get_val_u32(g, i));
    else if (t == GGUF_TYPE_INT32) q = type_quality(gguf_get_val_i32(g, i));
  }
  gguf_free(g);
  return q;
}

static int model_quality(const string &name, const string &path) {
  if (quant_named(name)) return quant_quality(name);
  if (!path.empty()) {
    int q = gguf_quality(path);
    if (q >= 0) return q;
  }
  return quant_quality(name);
}

static bool weak_quant(const string &name) {
  string n = lower(base_name(name));
  for (const char *q : {"q1", "q2", "iq1", "iq2", "tq1", "tq2", "f32"})
    if (n.find(q) != string::npos) return true;
  return false;
}

static bool same_model(const ModelFamily &a, const ModelFamily &b) {
  if (a.name.empty() || a.name != b.name || a.variant != b.variant || a.version != b.version) return false;
  if (a.params > 0) return b.params > 0 && std::fabs(a.params - b.params) <= 0.05;
  return b.params == 0;
}

static ModelFamily file_family(const string &name, const string &path) {
  ModelFamily fam = model_family(name);
  if (path.empty() || (fam.params > 0 && !(fam.version == std::vector<int>{1} && lower(name).find('1') == string::npos))) return fam;
  ModelFamily inner = model_family(gguf_name(path));
  if (inner.name.empty()) return fam;
  if (fam.name.empty() || fam.name == inner.name) {
    if (fam.name.empty()) fam = inner;
    if (fam.params == 0) fam.params = inner.params;
    if (fam.variant.empty()) fam.variant = inner.variant;
    if (fam.version == std::vector<int>{1} && inner.version != std::vector<int>{1}) fam.version = inner.version;
  }
  return fam;
}

// Order among types of similar quality. On a CPU, Q4_K_S answers fastest, and IQ4 and Q4_0 read prompts slower.
static int cpu_speed(const string &name) {
  string n = lower(base_name(name));
  return n.find("k_s") != string::npos ? 2 : n.find("iq") == string::npos ? 1 : 0;
}

Faster find_faster(const string &current, const string &path, const ModelFamily &family, int64_t bytes,
                   const std::vector<Upgrade> &known, const std::atomic<bool> &cancel) {
  Faster best;
  if (bytes <= 0 || family.name.empty()) return best;
  int cur = model_quality(current, path);
  int best_rank = -1;
  auto consider = [&](const string &name, const string &url, const string &local, int64_t size, ModelFamily fam) {
    // A file that is barely smaller is not worth a download, and IQ4 is no faster than a Q4_K_M 11% larger.
    if (size <= 0 || size > bytes * (cpu_speed(name) ? 0.9 : 0.85) || weak_quant(name)) return;
    if (lower(name).find("mmproj") != string::npos) return;
    if (!same_model(family, fam)) return;
    int rank = model_quality(name, local);
    if (rank < 5 || rank < cur - 1) return;
    int speed = cpu_speed(name), best_speed = cpu_speed(best.name);
    bool tie = rank == best_rank && speed == best_speed;
    bool better = best.name.empty() || rank > best_rank || (rank == best_rank && speed > best_speed) || (tie && size < best.bytes) ||
                  (tie && size == best.bytes && best.path.empty() && !local.empty());
    if (!better) return;
    best.name = name, best.url = url, best.path = local, best.bytes = size;
    best_rank = rank;
  };

  for (const Upgrade &u : known) {
    if (!u.path.empty() && !path.empty() && u.path == path) continue;
    string name = u.name.empty() ? base_name(u.path) : u.name;
    consider(name, u.url, u.path, u.bytes, file_family(name, u.path));
  }
  if (cancel || !best.name.empty()) return best;

  string q;
  for (unsigned char c : family.label.substr(0, family.label.find('-')))
    if (std::isalnum(c)) q += (char)c;
  std::vector<string> authors = {"unsloth", "ggml-org", "lmstudio-community", "bartowski"};
  static const std::map<string, string> homes = {{"lfm", "LiquidAI"}, {"qwen", "Qwen"}, {"gemma", "google"}, {"granite", "ibm-granite"},
                                                 {"mistral", "mistralai"}, {"ministral", "mistralai"}, {"olmo", "allenai"}, {"smollm", "HuggingFaceTB"}};
  auto h = homes.find(family.name);
  if (h != homes.end()) authors.insert(authors.begin(), h->second);
  authors.push_back("");
  std::vector<json> res(authors.size());
  std::vector<std::thread> th;
  for (size_t i = 0; i < authors.size(); i++)
    th.emplace_back([&, i] {
      string url = "https://huggingface.co/api/models?search=" + q + "&filter=gguf&direction=-1&limit=" +
                   (authors[i].empty() ? "40&sort=downloads" : "40&sort=createdAt&author=" + authors[i]);
      res[i] = fetch(url);
    });
  for (auto &t : th) t.join();
  if (cancel) return best;

  bool any = false;
  std::vector<string> repos;
  std::set<string> seen;
  for (size_t i = 0; i < res.size(); i++) {
    if (!res[i].is_array()) continue;
    any = true;
    for (size_t k = 0; k < res[i].size() && repos.size() < 8; k++) {
      const json &m = res[i].at(k);
      string id = str(m, "id");
      if (hf_repo_id(id) != id || id.empty() || !seen.insert(id).second) continue;
      ModelFamily rf = model_family(base_name(id));
      if (rf.name != family.name) continue;
      if (rf.variant != family.variant && !rf.variant.empty()) continue;
      if (rf.version != family.version && rf.version != std::vector<int>{1}) continue;
      if (family.params > 0 && rf.params > 0 && std::fabs(rf.params - family.params) > 0.05) continue;
      repos.push_back(id);
    }
  }
  if (!any) {
    best.error = "Could not reach Hugging Face.";
    return best;
  }

  for (const string &id : repos) {
    if (cancel) return best;
    string err;
    auto files = hf_list(id, err);
    if (!err.empty() && best.error.empty()) best.error = err;
    for (auto &f : files) {
      string name = base_name(f.path);
      string local;
      int64_t size = f.size;
      for (const Upgrade &u : known)
        if (!u.path.empty() && base_name(u.path) == name) local = u.path, size = u.bytes > 0 ? u.bytes : size;
      consider(name, hf_file_url(id, f.path), local, size, model_family(name));
    }
  }
  if (!best.name.empty()) best.error.clear();
  return best;
}
