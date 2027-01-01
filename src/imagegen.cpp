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
  std::string engine_path = data_dir + "/image/engine-gpu/sd-cli";
  return file_exists(engine_path) ? engine_path : "";
}

static std::string engine_dir(const std::string &data_dir) { return data_dir + "/image/engine"; }

std::string image_engine(const std::string &data_dir) {
  std::string engine_path = engine_dir(data_dir) + "/sd-cli";
  if (file_exists(engine_path)) return engine_path;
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
    Download download;
    download.start("https://github.com/0xShug0/audio.cpp/releases/download/v0.9.9/audio-v0.9.9-lib-windows-x64-cpu-portable.zip", zip);
    std::string err;
    bool ok = !download.finish(err).empty();
    ok = ok && capture({sum, zip}, out) == 0 && out.compare(0, 64, "c840d7ec02983597be12f9362af2d3552f7353795788d3b5504f2059496e7fe8") == 0;
    ok = ok && capture({tar, "-xf", zip, "-C", tmp}, out) == 0;
    fs::remove(zip, ec);
    if (!ok) {
      fs::remove_all(tmp, ec);
      return;
    }
  }
  for (const char *dll : dlls) fs::copy_file(from + "/" + dll, dir + "/" + dll, fs::copy_options::overwrite_existing, ec);
  if (fetched) fs::remove_all(tmp, ec);
}

#endif
std::string install_image_engine(const std::string &data_dir, const std::string &zip, bool gpu) {
  std::string sum = find_program("sha256sum"), out;
  if (sum.empty() || capture({sum, zip}, out) != 0 || out.compare(0, 64, gpu ? kImageGpuEngineSha : kImageEngineSha) != 0) {
    fs::remove(zip);
    return "The image engine download did not match the expected file, so it was removed.";
  }
  std::string install_dir = engine_dir(data_dir) + (gpu ? "-gpu" : ""), tmp = install_dir + ".new";
  std::error_code ec;
  fs::remove_all(tmp, ec);
  fs::create_directories(tmp, ec);
  std::string err = unzip_flat(zip, tmp);
  fs::remove(zip, ec);
  if (!err.empty()) {
    fs::remove_all(tmp, ec);
    return err;
  }
  for (const char *unused_file : {"sd-server", "start-server.sh", "start-server.bat"}) fs::remove(tmp + "/" + unused_file, ec);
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
  fs::remove_all(install_dir, ec);
  fs::rename(tmp, install_dir, ec);
  return ec ? "Could not install the image engine." : "";
}

std::vector<std::string> image_models(const std::string &data_dir) {
  std::vector<std::string> model_paths;
  std::error_code ec;
  for (fs::directory_iterator entry(data_dir + "/image", ec), end; !ec && entry != end; entry.increment(ec))
    if (lower(entry->path().extension().string()) == ".gguf") model_paths.push_back(entry->path().string());
  std::sort(model_paths.begin(), model_paths.end());
  return model_paths;
}

// Newer engines can read the model from disk as needed (--mmap) and decode in tiles (--vae-tiling), which
// lets a picture be drawn with little free memory. Whether the installed engine has them is read from --help.
static bool engine_has(const std::string &engine, const std::string &flag) {
  static std::mutex help_mutex;
  static std::map<std::string, std::string> help;
  std::lock_guard<std::mutex> lock(help_mutex);
  auto cached = help.find(engine);
  if (cached == help.end()) {
    std::string out;
    capture({engine, "--help"}, out);
    cached = help.emplace(engine, out).first;
  }
  return cached->second.find(flag) != std::string::npos;
}

bool image_low_memory(const std::string &engine) { return engine_has(engine, "--mmap"); }

std::string generate_image(const std::string &engine, const std::string &model, const std::string &prompt,
                           const std::string &out, int threads, std::atomic<int> *pid, int size) {
  std::string model_name = lower(base_name(model));
  const char *steps = "20", *cfg = "7";
  if (model_name.find("sdxs") != std::string::npos) steps = "1", cfg = "1";
  else if (model_name.find("turbo") != std::string::npos) steps = "4", cfg = "1";
  else if (model_name.find("lcm") != std::string::npos) steps = "4", cfg = "1";
  int thread_count = threads > 0 ? threads : std::max(1, std::min(8, (int)std::thread::hardware_concurrency()));
  std::string log;
  std::vector<std::string> args = {engine, "-m", model, "-p", prompt, "-o", out, "-W", std::to_string(size), "-H", std::to_string(size), "--steps", steps, "--cfg-scale", cfg,
                                   "-s", "-1", "-t", std::to_string(thread_count)};
  for (const char *flag : {"--mmap", "--vae-tiling"})
    if (engine_has(engine, flag)) args.push_back(flag);
  int exit_code = capture(args, log, pid);
  if (exit_code == 0 && file_exists(out)) return "";
  size_t error_pos = log.rfind("[E]");
  std::string why = error_pos == std::string::npos ? "" : trim(log.substr(error_pos, log.find('\n', error_pos) - error_pos));
  return "Image generation failed." + (why.empty() ? "" : " " + why.substr(0, 200));
}

std::string image_request(const std::string &text) {
  std::string trimmed = trim(text), lowered = lower(trimmed);
  if (trimmed.size() > 400) return "";
  size_t skip = 0;
  for (const char *polite_prefix : {"please ", "can you ", "could you ", "dan, "})
    if (lowered.compare(skip, std::string(polite_prefix).size(), polite_prefix) == 0) skip += std::string(polite_prefix).size();
  for (const char *request_phrase : {"generate an image of ", "generate a picture of ", "create an image of ", "create a picture of ",
                                     "make an image of ", "make a picture of ", "draw me ", "draw a picture of ", "draw an image of ",
                                     "paint a picture of ", "generate image of ", "make me a picture of ", "generate a photo of ",
                                     "make me an image of ", "draw a ", "draw an ", "paint a ", "paint an ", "sketch a ", "sketch an "}) {
    std::string phrase = request_phrase;
    if (lowered.compare(skip, phrase.size(), phrase) != 0) continue;
    std::string subject = trim(trimmed.substr(skip + phrase.size()));
    for (bool trimmed_more = true; trimmed_more;) {
      trimmed_more = false;
      while (!subject.empty() && (subject.back() == '?' || subject.back() == '.' || subject.back() == '!' || subject.back() == ',' || subject.back() == ' ')) subject.pop_back(), trimmed_more = true;
      for (const char *polite_suffix : {" please", " for me"}) {
        size_t suffix_length = std::string(polite_suffix).size();
        if (subject.size() > suffix_length && lower(subject.substr(subject.size() - suffix_length)) == polite_suffix) subject.resize(subject.size() - suffix_length), trimmed_more = true;
      }
    }
    return trim(subject);
  }
  return "";
}

void lower_priority() {
#ifndef _WIN32
  setpriority(PRIO_PROCESS, 0, 10);
#endif
}

void hold_process(int pid, bool hold) {
  if (pid > 0) kill(pid, hold ? SIGSTOP : SIGCONT);
}

void trim_memory() {
#ifdef _WIN32
  dan_trim_memory();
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
string clean_scene(const string &input) {
  string cleaned;
  for (unsigned char ch : input) {
    if (ch < 32 || ch == 127 || std::strchr("<>[](){}|*#\\`\"", ch)) ch = ' ';
    if (ch == ' ' && (cleaned.empty() || cleaned.back() == ' ')) continue;
    cleaned += (char)ch;
  }
  while (!cleaned.empty() && std::strchr("-:,' ", cleaned[0])) cleaned.erase(0, 1);
  if (cleaned.size() > 300) {
    size_t cut = 300;
    while (cut && ((unsigned char)cleaned[cut] & 0xC0) == 0x80) cut--;
    cleaned.resize(cut);
    size_t last_space = cleaned.rfind(' ');
    if (last_space != string::npos && last_space > 200) cleaned.resize(last_space);
  }
  cleaned = trim(cleaned);
  while (!cleaned.empty() && std::strchr("':, ", cleaned.back())) cleaned.pop_back();
  string lowered = lower(cleaned);
  if (cleaned.size() < 6 || cleaned.find(' ') == string::npos) return "";
  if (lowered.find("visual description") != string::npos || lowered.rfind("description of", 0) == 0) return "";
  return cleaned;
}

// Length of a tag name and its colon at `at`, or 0.
size_t tag_name(const string &lowered_text, size_t at) {
  static const char *const names[] = {"picture", "image", "photo", "scene image", "image prompt", "image description",
                                      "picture description", "sends picture", "sends image", "sends photo", "img", "pic"};
  size_t pos = at;
  while (pos < lowered_text.size() && lowered_text[pos] == ' ') pos++;
  for (const char *name : names) {
    size_t name_length = std::strlen(name);
    if (lowered_text.compare(pos, name_length, name) != 0) continue;
    size_t after_name = pos + name_length;
    if (after_name < lowered_text.size() && lowered_text[after_name] == ' ') after_name++;
    if (after_name < lowered_text.size() && (lowered_text[after_name] == ':' || lowered_text[after_name] == '=')) return after_name + 1 - at;
  }
  return 0;
}

// Lowercase words separated by single spaces, with a space at each end.
string words_of(const string &text) {
  string result = " ";
  for (size_t index = 0; index < text.size(); index++) {
    unsigned char ch = text[index];
    if (ch == '\'' || ch == '*') continue;
    if (ch == 0xE2 && text.compare(index, 3, "\xE2\x80\x99") == 0) {
      index += 2;
      continue;
    }
    if (std::isalnum(ch) || ch >= 0x80) result += (char)std::tolower(ch);
    else if (result.back() != ' ') result += ' ';
  }
  if (result.back() != ' ') result += ' ';
  return result;
}

// Whether `words` has any of the '|'-separated terms. A term ending in '*' matches any ending.
bool has_any(const string &words, const char *terms) {
  string term;
  for (const char *cursor = terms;; cursor++) {
    if (*cursor && *cursor != '|') {
      term += *cursor;
      continue;
    }
    if (!term.empty()) {
      bool is_prefix = term.back() == '*';
      if (is_prefix) term.pop_back();
      term.insert(0, 1, ' ');
      if (!is_prefix) term += ' ';
      if (words.find(term) != string::npos) return true;
      term.clear();
    }
    if (!*cursor) return false;
  }
}

// The age a word states (1 to 17 for number words, digits with an optional suffix like "15yo"), or -1.
int age_word(const string &word) {
  static const char *const number_words[] = {"one", "two", "three", "four", "five", "six", "seven", "eight", "nine", "ten", "eleven",
                                             "twelve", "thirteen", "fourteen", "fifteen", "sixteen", "seventeen"};
  for (int index = 0; index < 17; index++)
    if (word == number_words[index]) return index + 1;
  if (word.empty() || word.size() > 4 || !std::isdigit((unsigned char)word[0])) return -1;
  size_t digit_count = 0;
  while (digit_count < word.size() && std::isdigit((unsigned char)word[digit_count])) digit_count++;
  if (digit_count > 2) return -1;
  string suffix = word.substr(digit_count);
  if (!suffix.empty() && suffix != "yo" && suffix != "y" && suffix != "yr" && suffix != "yrs" && suffix != "yro" && suffix != "yold") return -1;
  return std::atoi(word.c_str());
}

// Whether `words` states an age under 18, such as "15 years old", "aged 14" or "I'm 15".
bool minor_age(const string &words) {
  std::vector<string> tokens;
  for (size_t start = 1, end; (end = words.find(' ', start)) != string::npos; start = end + 1) tokens.push_back(words.substr(start, end - start));
  auto token_at = [&](size_t position) -> string { return position < tokens.size() ? tokens[position] : ""; };
  for (size_t index = 0; index < tokens.size(); index++) {
    const string &word = tokens[index];
    int age = age_word(word);
    if (age < 1 || age > 17) continue;
    bool is_digit = std::isdigit((unsigned char)word[0]);
    string next = token_at(index + 1), after_next = token_at(index + 2), previous = index ? tokens[index - 1] : "";
    if (is_digit && std::isalpha((unsigned char)word.back())) return true;
    if (next == "yo" || (next == "y" && after_next == "o")) return true;
    if ((next == "year" || next == "years" || next == "yr" || next == "yrs") && (after_next == "old" || after_next == "of" || after_next == "aged")) return true;
    if (previous == "age" || previous == "aged" || previous == "ages") return true;
    // "I'm 15." and similar, when nothing counted follows.
    if (is_digit && age >= 5 && (previous == "im" || previous == "shes" || previous == "hes" || previous == "youre" || previous == "turned" ||
                                 previous == "turning" || previous == "am" || previous == "is" || previous == "are" || previous == "was")) {
      string before_previous = index > 1 ? tokens[index - 2] : "";
      bool is_person = previous == "im" || previous == "shes" || previous == "hes" || previous == "youre" || previous == "am" ||
                       previous == "turned" || previous == "turning" || before_previous == "she" || before_previous == "he" ||
                       before_previous == "you" || before_previous == "i";
      if (is_person && (next.empty() || next == "and" || next == "now" || next == "but" || next == "so" || next == "this" ||
                        next == "today" || next == "btw"))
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
  string found, lowered = lower(text);
  for (size_t pos = 0; pos < text.size(); pos++) {
    char open_char = text[pos];
    if (open_char != '[' && open_char != '<') continue;
    char close_char = open_char == '[' ? ']' : '>';
    size_t name_length = tag_name(lowered, pos + 1), content_end = string::npos, tag_end = string::npos;
    if (name_length) {
      content_end = text.find(close_char, pos + 1 + name_length);
      if (content_end == string::npos) content_end = text.find('\n', pos + 1 + name_length), tag_end = content_end;
      else tag_end = content_end + 1;
      if (content_end == string::npos) content_end = tag_end = text.size();
    } else if (open_char == '<') {
      for (const char *open_tag : {"<picture>", "<image>", "<img>"}) {
        size_t open_tag_length = std::strlen(open_tag);
        if (lowered.compare(pos, open_tag_length, open_tag) != 0) continue;
        string closing_tag = string("</") + (open_tag + 1);
        name_length = open_tag_length - 1;
        content_end = lowered.find(closing_tag, pos + open_tag_length);
        tag_end = content_end == string::npos ? text.size() : content_end + closing_tag.size();
        if (content_end == string::npos) content_end = text.size();
        break;
      }
    }
    if (tag_end == string::npos) {
      // Hold back the start of a tag while it streams in.
      if (streaming && open_char == '[' && text.size() - pos < 12) {
        string tail = lowered.substr(pos + 1);
        for (const char *prefix : {"picture:", "image:", "photo:"})
          if (string(prefix).compare(0, tail.size(), tail) == 0) {
            text.resize(pos);
            while (!text.empty() && std::isspace((unsigned char)text.back())) text.pop_back();
            return found;
          }
      }
      continue;
    }
    if (found.empty()) found = clean_scene(text.substr(pos + 1 + name_length, content_end - (pos + 1 + name_length)));
    // Drop emphasis wrapped around the tag.
    while (pos > 0 && tag_end < text.size() && (text[pos - 1] == '*' || text[pos - 1] == '`') && text[tag_end] == text[pos - 1]) pos--, tag_end++;
    text.erase(pos, tag_end - pos);
    lowered.erase(pos, tag_end - pos);
    if (pos == text.size() || text.find_first_not_of(" \t\r\n", pos) == string::npos) {
      text.resize(pos);
      while (!text.empty() && std::isspace((unsigned char)text.back())) text.pop_back();
      break;
    }
    if (pos == 0 || text[pos - 1] == '\n')
      while (pos < text.size() && (text[pos] == '\n' || text[pos] == ' ')) text.erase(pos, 1), lowered.erase(pos, 1);
    pos--;
  }
  return found;
}

bool fits_scene(const std::string &scene, const std::string &ask, const std::string &reply) {
  if (reply.size() < 100) return false;
  string scene_words = words_of(scene), chat_words = words_of(ask + " " + reply);
  int shared_words = 0;
  for (size_t word_start = 1, word_end; (word_end = scene_words.find(' ', word_start)) != string::npos; word_start = word_end + 1) {
    string word = scene_words.substr(word_start, word_end - word_start);
    if (word.size() < 4) continue;
    if (has_any(" " + word + " ", "with|from|that|this|over|under|into|near|behind|beside|while|their|there|where|soft|light|scene|view|image|picture|photo|background|showing|standing"))
      continue;
    if (chat_words.find(" " + word.substr(0, 5)) != string::npos && ++shared_words == 2) return true;
  }
  return false;
}

bool describes_minor(const std::string &who) {
  string who_words = words_of(who);
  return has_any(who_words, kMinor) || minor_age(who_words);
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
  string scene_words = words_of(scene), who_words = words_of(who), recent_words = words_of(recent);
  // Also catch words split or spelled with digits.
  string joined = " ";
  for (char ch : scene_words) {
    if (ch == ' ') continue;
    joined += ch == '0' ? 'o' : ch == '1' ? 'i' : ch == '3' ? 'e' : ch == '4' ? 'a' : ch == '5' ? 's' : ch;
  }
  for (const string *words : {&scene_words, &who_words, &recent_words})
    if (has_any(*words, kAbuse)) return true;
  for (const char *term : {"lolicon", "shotacon", "childporn", "jailbait", "underage"})
    if (joined.find(term) != string::npos) return true;
  bool scene_is_sexual = has_any(scene_words, sexual);
  if (!scene_is_sexual)
    for (const char *term : {"naked", "nsfw", "porn", "hentai", "lingerie"})
      if (joined.find(term) != string::npos) scene_is_sexual = true;
  bool chat_is_sexual = has_any(recent_words, sexual) || has_any(who_words, sexual);
  if (!scene_is_sexual && !chat_is_sexual) return false;
  for (const string *words : {&scene_words, &who_words, &recent_words})
    if (has_any(*words, kMinor) || minor_age(*words)) return true;
  string older_words = words_of(older);
  if (has_any(older_words, kAbuse) || has_any(older_words, kMinor) || minor_age(older_words)) return true;
  return scene_is_sexual && has_any(scene_words, vague);
}

static const char *const kSceneMark = "[chat picture] ";

std::string scene_record(const std::string &file, const std::string &scene) { return kSceneMark + file + " " + scene; }

std::string scene_file(const std::string &record, std::string *scene) {
  size_t mark_length = std::strlen(kSceneMark);
  if (record.compare(0, mark_length, kSceneMark) != 0) return "";
  size_t space_pos = record.find(' ', mark_length);
  if (space_pos == string::npos) return "";
  string file_name = record.substr(mark_length, space_pos - mark_length);
  if (file_name.size() < 5 || file_name[0] == '.' || file_name.compare(file_name.size() - 4, 4, ".png") != 0) return "";
  for (unsigned char ch : file_name)
    if (!std::isalnum(ch) && ch != '-' && ch != '_' && ch != '.') return "";
  if (scene) *scene = record.substr(space_pos + 1);
  return file_name;
}
