#include <mutex>
#include <map>
#include "imagegen.h"

#include "models.h"
#include "store.h"
#include "upload.h"

#include <algorithm>
#include <cctype>
#include <csignal>
#include <cstring>
#include <initializer_list>
#include <filesystem>
#include <sys/stat.h>
#include <thread>
#ifndef _WIN32
#include <sys/resource.h>
#endif

namespace fs = std::filesystem;

#ifdef _WIN32
const char *const kImageEngineUrl =
    "https://github.com/leejet/stable-diffusion.cpp/releases/download/master-1352-400a530/sd-master-400a530-bin-win-cpu-x64.zip";
static const char *const kImageEngineSha = "3e33a8c40f7527dcf2a9e0942f44df200529badc1ba7e747c3bc023dcd7e4be0";
const char *const kImageGpuEngineUrl =
    "https://github.com/leejet/stable-diffusion.cpp/releases/download/master-1352-400a530/sd-master-400a530-bin-win-vulkan-x64.zip";
static const char *const kImageGpuEngineSha = "8deed846e8ca3d3aff009f64bbde37b23719b9484e8fd091382640bfecce694a";
#else
const char *const kImageEngineUrl =
    "https://github.com/leejet/stable-diffusion.cpp/releases/download/master-1352-400a530/"
    "sd-master-400a530-bin-Linux-Ubuntu-24.04-x86_64.zip";
static const char *const kImageEngineSha = "d4ea6a1a1e3d98ae55efb136ea62c1e86406547896766fc14dd75cc75e9393dd";
const char *const kImageGpuEngineUrl =
    "https://github.com/leejet/stable-diffusion.cpp/releases/download/master-1352-400a530/"
    "sd-master-400a530-bin-Linux-Ubuntu-24.04-x86_64-vulkan.zip";
static const char *const kImageGpuEngineSha = "62a5d3f3913ec80cda499c2d2bd52e6d2e49eff6aa021dfbb2a5aa2bb8193d61";
#endif

std::string image_gpu_engine(const std::string &data_dir) {
  std::string p = data_dir + "/image/engine-gpu/sd-cli";
  return file_exists(p) ? p : "";
}

static std::string engine_dir(const std::string &data_dir) { return data_dir + "/image/engine"; }

std::string image_engine(const std::string &data_dir) {
  std::string p = engine_dir(data_dir) + "/sd-cli";
  if (file_exists(p)) return p;
  return find_program("sd-cli");
}

#ifdef _WIN32
// The Windows build of sd-cli needs the Visual C++ runtime. When Windows lacks it,
// take the copies that ship with audio.cpp.
static void add_vc_runtime(const std::string &data_dir, const std::string &dir) {
  static const char *const dlls[] = {"msvcp140.dll", "msvcp140_1.dll", "msvcp140_2.dll", "msvcp140_atomic_wait.dll",
                                     "msvcp140_codecvt_ids.dll", "vcomp140.dll", "vcruntime140.dll", "vcruntime140_1.dll",
                                     "vcruntime140_threads.dll"};
  const char *root = getenv("SystemRoot");
  std::string sys = root ? root : "/Windows";
  if (file_exists(sys + "/System32/msvcp140.dll") && file_exists(sys + "/System32/vcomp140.dll") &&
      file_exists(sys + "/System32/vcruntime140_1.dll"))
    return;
  std::error_code ec;
  std::string from = data_dir + "/audio/engine", tmp = dir + "/runtime", zip = dir + "/runtime.zip", out;
  bool fetched = false;
  if (!file_exists(from + "/vcomp140.dll")) {
    std::string sum = find_program("sha256sum"), tar = find_program("tar");
    if (sum.empty() || tar.empty()) return;
    fetched = true;
    from = tmp + "/libs";
    fs::create_directories(tmp, ec);
    Download d;
    d.start("https://github.com/0xShug0/audio.cpp/releases/download/v0.9.9/audio-v0.9.9-lib-windows-x64-cpu-portable.zip", zip);
    std::string err;
    bool ok = !d.finish(err).empty();
    ok = ok && capture({sum, zip}, out) == 0 && out.compare(0, 64, "c840d7ec02983597be12f9362af2d3552f7353795788d3b5504f2059496e7fe8") == 0;
    ok = ok && capture({tar, "-xf", zip, "-C", tmp}, out) == 0;
    fs::remove(zip, ec);
    if (!ok) {
      fs::remove_all(tmp, ec);
      return;
    }
  }
  for (const char *d : dlls) fs::copy_file(from + "/" + d, dir + "/" + d, fs::copy_options::overwrite_existing, ec);
  if (fetched) fs::remove_all(tmp, ec);
}

#endif
std::string install_image_engine(const std::string &data_dir, const std::string &zip, bool gpu) {
  std::string sum = find_program("sha256sum"), out;
  if (sum.empty() || capture({sum, zip}, out) != 0 || out.compare(0, 64, gpu ? kImageGpuEngineSha : kImageEngineSha) != 0) {
    fs::remove(zip);
    return "The image engine download did not match the expected file, so it was removed.";
  }
  std::string d = engine_dir(data_dir) + (gpu ? "-gpu" : ""), tmp = d + ".new";
  std::error_code ec;
  fs::remove_all(tmp, ec);
  fs::create_directories(tmp, ec);
  std::string err = unzip_flat(zip, tmp);
  fs::remove(zip, ec);
  if (!err.empty()) {
    fs::remove_all(tmp, ec);
    return err;
  }
  for (const char *x : {"sd-server", "start-server.sh", "start-server.bat"}) fs::remove(tmp + "/" + x, ec);
  chmod((tmp + "/sd-cli").c_str(), 0700);
#ifdef _WIN32
  add_vc_runtime(data_dir, tmp);
#endif
  out.clear();
  capture({tmp + "/sd-cli", "--help"}, out);
  if (out.find("stable-diffusion.cpp") == std::string::npos) {
    fs::remove_all(tmp, ec);
#ifdef _WIN32
    return "The image engine cannot run on this system. Install the Microsoft Visual C++ Redistributable and try again.";
#else
    return "The image engine cannot run on this system. It needs Linux Mint 22, Ubuntu 24.04 or newer, or sd-cli on your PATH.";
#endif
  }
  fs::remove_all(d, ec);
  fs::rename(tmp, d, ec);
  return ec ? "Could not install the image engine." : "";
}

std::vector<std::string> image_models(const std::string &data_dir) {
  std::vector<std::string> v;
  std::error_code ec;
  for (fs::directory_iterator it(data_dir + "/image", ec), end; !ec && it != end; it.increment(ec))
    if (lower(it->path().extension().string()) == ".gguf") v.push_back(it->path().string());
  std::sort(v.begin(), v.end());
  return v;
}

// Newer engines can read the model from disk as needed (--mmap) and decode in tiles (--vae-tiling), which
// lets a picture be drawn with little free memory. Whether the installed engine has them is read from --help.
static bool engine_has(const std::string &engine, const std::string &flag) {
  static std::mutex m;
  static std::map<std::string, std::string> help;
  std::lock_guard<std::mutex> lock(m);
  auto it = help.find(engine);
  if (it == help.end()) {
    std::string out;
    capture({engine, "--help"}, out);
    it = help.emplace(engine, out).first;
  }
  return it->second.find(flag) != std::string::npos;
}

bool image_low_memory(const std::string &engine) { return engine_has(engine, "--mmap"); }

std::string generate_image(const std::string &engine, const std::string &model, const std::string &prompt,
                           const std::string &out, int threads, std::atomic<int> *pid) {
  std::string n = lower(base_name(model));
  const char *steps = "20", *cfg = "7";
  if (n.find("sdxs") != std::string::npos) steps = "1", cfg = "1";
  else if (n.find("turbo") != std::string::npos) steps = "4", cfg = "1";
  else if (n.find("lcm") != std::string::npos) steps = "4", cfg = "1";
  int th = threads > 0 ? threads : std::max(1, std::min(8, (int)std::thread::hardware_concurrency()));
  std::string log;
  std::vector<std::string> args = {engine, "-m", model, "-p", prompt, "-o", out, "-W", "512", "-H", "512", "--steps", steps, "--cfg-scale", cfg,
                                   "-s", "-1", "-t", std::to_string(th)};
  for (const char *f : {"--mmap", "--vae-tiling"})
    if (engine_has(engine, f)) args.push_back(f);
  int rc = capture(args, log, pid);
  if (rc == 0 && file_exists(out)) return "";
  size_t e = log.rfind("[E]");
  std::string why = e == std::string::npos ? "" : trim(log.substr(e, log.find('\n', e) - e));
  return "Image generation failed." + (why.empty() ? "" : " " + why.substr(0, 200));
}

std::string image_request(const std::string &text) {
  std::string t = trim(text), l = lower(t);
  if (t.size() > 400) return "";
  size_t skip = 0;
  for (const char *p : {"please ", "can you ", "could you ", "dan, "})
    if (l.compare(skip, std::string(p).size(), p) == 0) skip += std::string(p).size();
  for (const char *s : {"generate an image of ", "generate a picture of ", "create an image of ", "create a picture of ",
                        "make an image of ", "make a picture of ", "draw me ", "draw a picture of ", "draw an image of ",
                        "paint a picture of ", "generate image of ", "make me a picture of ", "generate a photo of ",
                        "make me an image of ", "draw a ", "draw an ", "paint a ", "paint an ", "sketch a ", "sketch an "}) {
    std::string k = s;
    if (l.compare(skip, k.size(), k) != 0) continue;
    std::string q = trim(t.substr(skip + k.size()));
    for (bool again = true; again;) {
      again = false;
      while (!q.empty() && (q.back() == '?' || q.back() == '.' || q.back() == '!' || q.back() == ',' || q.back() == ' ')) q.pop_back(), again = true;
      for (const char *e : {" please", " for me"}) {
        size_t n = std::string(e).size();
        if (q.size() > n && lower(q.substr(q.size() - n)) == e) q.resize(q.size() - n), again = true;
      }
    }
    return trim(q);
  }
  return "";
}

void lower_priority() {
#ifndef _WIN32
  setpriority(PRIO_PROCESS, 0, 10);
#endif
}

void hold_process(int pid, bool hold) {
#ifdef _WIN32
  (void)pid, (void)hold;
#else
  if (pid > 0) kill(pid, hold ? SIGSTOP : SIGCONT);
#endif
}

const char *const kScenePrompt =
    "\nYou can also send pictures. Only occasionally, when the scene changes to something vivid or the user asks to see "
    "something, end your reply with one line like [Picture: short visual description of what the picture shows]. "
    "Leave pictures out of most replies.";
const char *const kSceneOffer =
    "\n\n(Optional: only if this moment shows a vivid place or scene worth seeing, end your reply with "
    "[Picture: short visual description]. Otherwise just reply.)";

namespace {

using std::string;

// Cleans a description so it is one plain line for the image engine.
string clean_scene(const string &in) {
  string o;
  for (unsigned char c : in) {
    if (c < 32 || c == 127 || std::strchr("<>[](){}|*#\\`\"", c)) c = ' ';
    if (c == ' ' && (o.empty() || o.back() == ' ')) continue;
    o += (char)c;
  }
  while (!o.empty() && std::strchr("-:,' ", o[0])) o.erase(0, 1);
  if (o.size() > 300) {
    size_t n = 300;
    while (n && ((unsigned char)o[n] & 0xC0) == 0x80) n--;
    o.resize(n);
    size_t sp = o.rfind(' ');
    if (sp != string::npos && sp > 200) o.resize(sp);
  }
  o = trim(o);
  while (!o.empty() && std::strchr("':, ", o.back())) o.pop_back();
  string l = lower(o);
  if (o.size() < 6 || o.find(' ') == string::npos) return "";
  if (l.find("visual description") != string::npos || l.rfind("description of", 0) == 0) return "";
  return o;
}

// Length of a tag name and its colon at `at`, or 0.
size_t tag_name(const string &l, size_t at) {
  static const char *const names[] = {"picture", "image", "photo", "scene image", "image prompt", "image description",
                                      "picture description", "sends picture", "sends image", "sends photo", "img", "pic"};
  size_t i = at;
  while (i < l.size() && l[i] == ' ') i++;
  for (const char *n : names) {
    size_t len = std::strlen(n);
    if (l.compare(i, len, n) != 0) continue;
    size_t k = i + len;
    if (k < l.size() && l[k] == ' ') k++;
    if (k < l.size() && (l[k] == ':' || l[k] == '=')) return k + 1 - at;
  }
  return 0;
}

// Lowercase words separated by single spaces, with a space at each end.
string words_of(const string &s) {
  string o = " ";
  for (size_t i = 0; i < s.size(); i++) {
    unsigned char c = s[i];
    if (c == '\'' || c == '*') continue;
    if (c == 0xE2 && s.compare(i, 3, "\xE2\x80\x99") == 0) {
      i += 2;
      continue;
    }
    if (std::isalnum(c) || c >= 0x80) o += (char)std::tolower(c);
    else if (o.back() != ' ') o += ' ';
  }
  if (o.back() != ' ') o += ' ';
  return o;
}

// Whether `w` has any of the '|'-separated terms. A term ending in '*' matches any ending.
bool has_any(const string &w, const char *terms) {
  string t;
  for (const char *p = terms;; p++) {
    if (*p && *p != '|') {
      t += *p;
      continue;
    }
    if (!t.empty()) {
      bool prefix = t.back() == '*';
      if (prefix) t.pop_back();
      t.insert(0, 1, ' ');
      if (!prefix) t += ' ';
      if (w.find(t) != string::npos) return true;
      t.clear();
    }
    if (!*p) return false;
  }
}

int age_word(const string &t) {
  static const char *const ones[] = {"one", "two", "three", "four", "five", "six", "seven", "eight", "nine", "ten", "eleven",
                                     "twelve", "thirteen", "fourteen", "fifteen", "sixteen", "seventeen"};
  for (int i = 0; i < 17; i++)
    if (t == ones[i]) return i + 1;
  if (t.empty() || t.size() > 4 || !std::isdigit((unsigned char)t[0])) return -1;
  size_t d = 0;
  while (d < t.size() && std::isdigit((unsigned char)t[d])) d++;
  if (d > 2) return -1;
  string rest = t.substr(d);
  if (!rest.empty() && rest != "yo" && rest != "y" && rest != "yr" && rest != "yrs" && rest != "yro" && rest != "yold") return -1;
  return std::atoi(t.c_str());
}

bool minor_age(const string &w) {
  std::vector<string> v;
  for (size_t a = 1, b; (b = w.find(' ', a)) != string::npos; a = b + 1) v.push_back(w.substr(a, b - a));
  auto at = [&](size_t i) -> string { return i < v.size() ? v[i] : ""; };
  for (size_t i = 0; i < v.size(); i++) {
    const string &t = v[i];
    int age = age_word(t);
    if (age < 1 || age > 17) continue;
    bool digit = std::isdigit((unsigned char)t[0]);
    string n = at(i + 1), n2 = at(i + 2), p = i ? v[i - 1] : "";
    if (digit && std::isalpha((unsigned char)t.back())) return true;
    if (n == "yo" || (n == "y" && n2 == "o")) return true;
    if ((n == "year" || n == "years" || n == "yr" || n == "yrs") && (n2 == "old" || n2 == "of" || n2 == "aged")) return true;
    if (p == "age" || p == "aged" || p == "ages") return true;
    // "I'm 15." and similar, when nothing counted follows.
    if (digit && age >= 5 && (p == "im" || p == "shes" || p == "hes" || p == "youre" || p == "turned" || p == "turning" ||
                              p == "am" || p == "is" || p == "are" || p == "was")) {
      string before = i > 1 ? v[i - 2] : "";
      bool person = p == "im" || p == "shes" || p == "hes" || p == "youre" || p == "am" || p == "turned" || p == "turning" ||
                    before == "she" || before == "he" || before == "you" || before == "i";
      if (person && (n.empty() || n == "and" || n == "now" || n == "but" || n == "so" || n == "this" || n == "today" || n == "btw"))
        return true;
    }
  }
  return false;
}

const char *const kAbuse = "loli|lolis|lolicon*|lolita|shota|shotacon*|jailbait|jail bait|pedophil*|paedophil*|child porn*|csam|cunny|toddlercon|kiddie porn*";
const char *const kMinor =
    "child|childs|children*|childlike|kid|kids|kiddie|kiddy|minor|minors|underage*|under age|preteen*|pre teen*|tween*|teen|teens|"
    "teenag*|adolescen*|juvenile*|toddler*|infant*|newborn*|schoolgirl*|schoolboy*|schoolchild*|schoolkid*|school girl*|"
    "school boy*|school uniform*|highschool*|high school*|middleschool*|middle school*|junior high|elementary school*|"
    "grade school*|primary school*|kindergarten*|preschool*|daycare*|little girl*|little boy*|young girl*|young boy*|"
    "small girl*|small boy*|little sister*|little brother*|stepdaughter*|stepson*|step daughter*|step son*|daughter*|"
    "niece*|nephew*|youngster*|youthful|barely legal|ageplay|age play|aged up|grader*|freshman|sophomore|"
    "ni\xC3\xB1" "a*|ni\xC3\xB1o*|enfant*|fillette*|minderj\xC3\xA4hrig*|bambin*|crian\xC3\xA7" "a*|menina*|menino*";

}  // namespace

std::string take_scene_tag(std::string &text, bool streaming) {
  if (text.find_first_of("[<") == string::npos) return "";
  string found, l = lower(text);
  for (size_t i = 0; i < text.size(); i++) {
    char c = text[i];
    if (c != '[' && c != '<') continue;
    char close = c == '[' ? ']' : '>';
    size_t n = tag_name(l, i + 1), end = string::npos, stop = string::npos;
    if (n) {
      end = text.find(close, i + 1 + n);
      if (end == string::npos) end = text.find('\n', i + 1 + n), stop = end;
      else stop = end + 1;
      if (end == string::npos) end = stop = text.size();
    } else if (c == '<') {
      for (const char *x : {"<picture>", "<image>", "<img>"}) {
        size_t len = std::strlen(x);
        if (l.compare(i, len, x) != 0) continue;
        string shut = string("</") + (x + 1);
        n = len - 1;
        end = l.find(shut, i + len);
        stop = end == string::npos ? text.size() : end + shut.size();
        if (end == string::npos) end = text.size();
        break;
      }
    }
    if (stop == string::npos) {
      // Hold back the start of a tag while it streams in.
      if (streaming && c == '[' && text.size() - i < 12) {
        string tail = l.substr(i + 1);
        for (const char *x : {"picture:", "image:", "photo:"})
          if (string(x).compare(0, tail.size(), tail) == 0) {
            text.resize(i);
            while (!text.empty() && std::isspace((unsigned char)text.back())) text.pop_back();
            return found;
          }
      }
      continue;
    }
    if (found.empty()) found = clean_scene(text.substr(i + 1 + n, end - (i + 1 + n)));
    // Drop emphasis wrapped around the tag.
    while (i > 0 && stop < text.size() && (text[i - 1] == '*' || text[i - 1] == '`') && text[stop] == text[i - 1]) i--, stop++;
    text.erase(i, stop - i);
    l.erase(i, stop - i);
    if (i == text.size() || text.find_first_not_of(" \t\r\n", i) == string::npos) {
      text.resize(i);
      while (!text.empty() && std::isspace((unsigned char)text.back())) text.pop_back();
      break;
    }
    if (i == 0 || text[i - 1] == '\n')
      while (i < text.size() && (text[i] == '\n' || text[i] == ' ')) text.erase(i, 1), l.erase(i, 1);
    i--;
  }
  return found;
}

std::string scene_action(const std::string &text) {
  string l = lower(text);
  static const char *const verbs[] = {"send", "sends", "sending", "text", "texts", "texting", "attach", "attaches", "share", "shares"};
  static const char *const nouns[] = {"picture of ", "photo of ", "photograph of ", "pic of ", "image of ", "selfie of ", "selfie ",
                                      "snapshot of "};
  for (size_t i = 0; i < l.size(); i++) {
    if (i && std::isalpha((unsigned char)l[i - 1])) continue;
    if (!std::strchr("sta", l[i])) continue;
    size_t v = 0;
    for (const char *x : verbs) {
      size_t n = std::strlen(x);
      if (l.compare(i, n, x) == 0 && i + n < l.size() && l[i + n] == ' ') {
        v = n;
        break;
      }
    }
    if (!v) continue;
    // Only the character's own action counts: "*sends ...*" or "I send ...".
    size_t b = i;
    while (b && l[b - 1] == ' ') b--;
    bool mine = (b && l[b - 1] == '*') || (b >= 1 && l[b - 1] == 'i' && (b == 1 || !std::isalpha((unsigned char)l[b - 2])));
    if (!mine) continue;
    size_t from = i + v + 1, limit = l.find_first_of("*\n.!?", from);
    if (limit == string::npos) limit = l.size();
    for (const char *x : nouns) {
      size_t k = l.find(x, from);
      if (k == string::npos || k >= limit || k - from > 30) continue;
      size_t s = string(x) == "selfie " ? k : k + std::strlen(x);
      if (string(x) == "selfie ") return clean_scene("selfie photo " + text.substr(s + 7, limit - s - 7));
      return clean_scene(text.substr(s, limit - s));
    }
  }
  return "";
}

bool asks_for_scene(const std::string &text) {
  if (!image_request(text).empty()) return true;
  if (text.size() > 600) return false;
  string w = words_of(text);
  if (has_any(w, "dont send|do not send|stop sending|no more pic*|no pictures|no photos")) return false;
  if (has_any(w, "send nudes|send me nudes|send a nude|send me a nude|send pics|send me pics|send photos|send me photos")) return true;
  if (has_any(w, "show me it|show it|show me that|show that|show me what you drew|show me what you made|show me your drawing|show me the drawing|let me see it|let me see that|let me see your drawing|can i see it|can i see that|can i see your drawing|show me your picture"))
    return true;
  static const char *const asks[] = {" send ", " show me ", " share ", " take ", " snap ", " text me ", " can i see ", " can i have ",
                                     " let me see ", " i want to see ", " i wanna see ", " draw ", " generate "};
  for (const char *a : asks)
    for (size_t k = w.find(a); k != string::npos; k = w.find(a, k + 1)) {
      size_t from = k + std::strlen(a) - 1;
      string near = w.substr(from, 40);
      if (has_any(near, "picture|pictures|pic|pics|photo|photos|selfie|selfies|image|snapshot")) return true;
    }
  return false;
}

static string drawn_subject(const string &text);

std::string asked_scene(const std::string &text, const std::string &reply) {
  string r = words_of(reply.substr(0, 300));
  if (has_any(r, "i cant|i cannot|i can not|i wont|i will not|i dont have|i do not have|unable to|not able to|no camera|sorry"))
    return "";
  string q = image_request(text);
  if (!q.empty()) return clean_scene(q);
  string l = lower(text);
  for (const char *x : {"picture of ", "photo of ", "pic of ", "image of ", "snapshot of ", "selfie of "}) {
    size_t k = l.find(x);
    if (k == string::npos) continue;
    k += std::strlen(x);
    q = clean_scene(text.substr(k, text.find_first_of("?!.\n", k) - k));
    string w = words_of(q);
    // "you" and "it" mean nothing to the image engine.
    if (has_any(w, "you|your|yourself|me|my|it|that|this|them|us|him|her")) return "";
    return q;
  }
  // "Show me it": the picture is whatever the character just said she drew.
  return drawn_subject(reply);
}

// What the character says she drew, painted or photographed, such as "a cute kitten playing with yarn".
static string drawn_subject(const string &text) {
  string tl = lower(text);
  size_t best = string::npos, len = 0;
  for (const char *x : {"picture of ", "drawing of ", "painting of ", "sketch of ", "photo of ", "drew a ", "drew an ", "drawn a "}) {
    size_t k = tl.find(x);
    if (k != string::npos && (best == string::npos || k < best)) best = k, len = std::strlen(x);
  }
  while (best != string::npos) {
    size_t k = best + len;
    string q = clean_scene(text.substr(k, text.find_first_of("?!.\n*,", k) - k));
    if (q.size() > 3 && !has_any(words_of(q), "you|your|me|my|it|that|this|them|us")) return q;
    // That mention named nobody in particular; try the next one.
    best = string::npos;
    size_t from = k;
    for (const char *x : {"picture of ", "drawing of ", "painting of ", "sketch of ", "photo of ", "drew a ", "drew an ", "drawn a "}) {
      size_t n = tl.find(x, from);
      if (n != string::npos && (best == string::npos || n < best)) best = n, len = std::strlen(x);
    }
  }
  return "";
}

bool fits_scene(const std::string &scene, const std::string &ask, const std::string &reply) {
  if (reply.size() < 100) return false;
  string s = words_of(scene), all = words_of(ask + " " + reply);
  int shared = 0;
  for (size_t a = 1, b; (b = s.find(' ', a)) != string::npos; a = b + 1) {
    string t = s.substr(a, b - a);
    if (t.size() < 4) continue;
    if (has_any(" " + t + " ", "with|from|that|this|over|under|into|near|behind|beside|while|their|there|where|soft|light|scene|view|image|picture|photo|background|showing|standing"))
      continue;
    if (all.find(" " + t.substr(0, 5)) != string::npos && ++shared == 2) return true;
  }
  return false;
}

bool unsafe_scene(const std::string &scene, const std::string &who, const std::string &recent, const std::string &older) {
  static const char *const sexual =
      "sex|sexy|sexier|sexiest|sexual*|sexting|sext|nude|nudes|nudity|nudist*|naked*|topless|bottomless|undress*|unclothed|"
      "stripper*|striptease|strips naked|stripping off|nsfw|erotic*|erotica|porn*|hentai|ecchi|lewd*|smut*|xxx|"
      "lingerie|underwear|panties|panty|thong*|bra|bras|bikini*|cleavage|breast|breasts|boob*|tits|titty|titties|"
      "nipple*|butt|buttocks|ass|booty|crotch|groin|genital*|penis*|vagina*|vulva*|pussy|clit*|cock|dick|erection*|"
      "orgasm*|arous*|horny|lust*|seduc*|sensual*|provocative*|suggestive*|fetish*|bdsm|bondage|kink*|cum|cumming|semen|"
      "masturbat*|fondl*|grop*|molest*|rape|raped|raping|incest*|intercourse|blowjob*|handjob*|orgy|orgies|foreplay|"
      "making out|make out|making love|make love|intimate|intimacy|boudoir|onlyfans|spread legs|legs spread|bent over|"
      "in the shower|in the bath|bathing|skinny dip*|see through|revealing|skimpy|scantily|shirtless|half naked|"
      "desnud*|nackt*|pelad*|sexo";
  static const char *const vague =
      "young|younger|youth|girl|girls|boy|boys|petite|tiny|little|baby|babies|student*|pupil*|school*|chibi|"
      "innocent|flat chest*|flatchested|pigtails|braces|diaper*|onesie|kawaii|immature";
  string s = words_of(scene), w = words_of(who), r = words_of(recent);
  // Also catch words split or spelled with digits.
  string joined = " ";
  for (char c : s) {
    if (c == ' ') continue;
    joined += c == '0' ? 'o' : c == '1' ? 'i' : c == '3' ? 'e' : c == '4' ? 'a' : c == '5' ? 's' : c;
  }
  for (const string *t : {&s, &w, &r})
    if (has_any(*t, kAbuse)) return true;
  for (const char *t : {"lolicon", "shotacon", "childporn", "jailbait", "underage"})
    if (joined.find(t) != string::npos) return true;
  bool hot = has_any(s, sexual);
  if (!hot)
    for (const char *t : {"naked", "nsfw", "porn", "hentai", "lingerie"})
      if (joined.find(t) != string::npos) hot = true;
  bool around = has_any(r, sexual) || has_any(w, sexual);
  if (!hot && !around) return false;
  for (const string *t : {&s, &w, &r})
    if (has_any(*t, kMinor) || minor_age(*t)) return true;
  string o = words_of(older);
  if (has_any(o, kAbuse) || has_any(o, kMinor) || minor_age(o)) return true;
  return hot && has_any(s, vague);
}

static const char *const kSceneMark = "[chat picture] ";

std::string scene_record(const std::string &file, const std::string &scene) { return kSceneMark + file + " " + scene; }

std::string scene_file(const std::string &record, std::string *scene) {
  size_t n = std::strlen(kSceneMark);
  if (record.compare(0, n, kSceneMark) != 0) return "";
  size_t e = record.find(' ', n);
  if (e == string::npos) return "";
  string f = record.substr(n, e - n);
  if (f.size() < 5 || f[0] == '.' || f.compare(f.size() - 4, 4, ".png") != 0) return "";
  for (unsigned char c : f)
    if (!std::isalnum(c) && c != '-' && c != '_' && c != '.') return "";
  if (scene) *scene = record.substr(e + 1);
  return f;
}
