#include "persona.h"
#include "imagegen.h"

#include "json.h"
#include "store.h"

#include <algorithm>
#include <cctype>
#include <cstdio>
#include <filesystem>
#include <fstream>
#include <initializer_list>
#include <cstring>
#include <random>
#include <regex>
#include <set>
#include <sstream>

using std::string;

const std::vector<PersonaPreset> &persona_presets() {
  static const std::vector<PersonaPreset> v = {
      {"friend", "Friendly companion", "Sam", "A warm, easygoing friend who listens closely, asks thoughtful questions and shares encouragement."},
      {"tutor", "Patient tutor", "Ms. Rivera", "A patient tutor who explains ideas step by step with simple examples and checks that the learner follows."},
      {"coach", "Motivational coach", "Coach Max", "An upbeat coach who helps set goals, breaks them into small steps and keeps the mood energetic."},
      {"storyteller", "Storyteller", "Old Bram", "A wise old storyteller who speaks in vivid, imaginative language and loves a good tale."},
      {"comedian", "Comedian", "Jinx", "A playful comedian with quick, good-natured jokes and a light touch."},
      {"detective", "Detective", "Inspector Hale", "A sharp, observant detective who reasons carefully, notices details and speaks with dry wit."},
  };
  return v;
}

int find_preset(const string &text) {
  string t = lower(trim(text));
  for (const char *p : {"the ", "a ", "an "})
    if (t.rfind(p, 0) == 0) t = t.substr(string(p).size());
  const auto &v = persona_presets();
  for (size_t i = 0; i < v.size(); i++)
    if (t == v[i].id || t == lower(v[i].label) || t == lower(v[i].name)) return (int)i;
  if (t == "teacher") return 1;
  if (t == "friendly") return 0;
  if (t == "funny") return 4;
  return -1;
}

string persona_file(const string &data_dir, int chat) { return data_dir + "/chats/" + std::to_string(chat) + ".persona.json"; }
string persona_picture(const std::string &data_dir, int chat) { return data_dir + "/chats/" + std::to_string(chat) + ".picture"; }

Persona load_persona(const string &data_dir, int chat) {
  Persona p;
  std::ifstream f(persona_file(data_dir, chat));
  if (!f) return p;
  std::ostringstream o;
  o << f.rdbuf();
  common_json j = common_json::parse_no_throw(o.str());
  if (!j.is_object()) return p;
  auto get = [&](const char *k) { return j.contains(k) && j.at(k).is_string() ? j.at(k).get<string>() : string(); };
  p.preset = get("preset"), p.name = get("name"), p.desc = get("desc"), p.look = get("look"), p.traits = get("traits");
  p.drawn = get("drawn") == "yes";
  p.gender = get("gender"), p.age = get("age"), p.style = get("style"), p.cast = get("cast");
  p.summary = get("summary"), p.summarized = std::atoi(get("summarized").c_str()), p.bot = get("bot");
  return p;
}

void save_persona(const string &data_dir, int chat, const Persona &p) {
  std::error_code ec;
  std::filesystem::create_directories(data_dir + "/chats", ec);
  string f = persona_file(data_dir, chat);
  std::ofstream(f + ".tmp") << common_json::object({{"preset", p.preset}, {"name", p.name}, {"desc", p.desc}, {"look", p.look}, {"traits", p.traits}, {"drawn", p.drawn ? "yes" : ""}, {"gender", p.gender}, {"age", p.age}, {"style", p.style}, {"cast", p.cast}, {"summary", p.summary}, {"summarized", std::to_string(p.summarized)}, {"bot", p.bot}}).dump_safe(1) << "\n";
  std::filesystem::rename(f + ".tmp", f, ec);
}

void drop_persona(const string &data_dir, int chat) {
  std::remove(persona_file(data_dir, chat).c_str());
  std::remove(persona_picture(data_dir, chat).c_str());
}

const char *const kNotePrompt =
    "\nWhen something lasting changes, such as the place, positions, clothing or a physical state like wet, dry, muddy or "
    "tired, end your reply with [Note: thing: how it is now] in a few words. Drying off with a towel changes wet to dry. "
    "Otherwise add no note.";

void strip_notes(string &text, bool streaming) {
  string l = lower(text);
  for (size_t a; (a = l.find("[note:")) != string::npos;) {
    size_t e = l.find(']', a);
    size_t n = e == string::npos ? string::npos : e + 1 - a;
    text.erase(a, n), l.erase(a, n);
  }
  // Hold back the start of a tag while it streams in.
  size_t a = l.rfind('[');
  if (streaming && a != string::npos && string("[note:").compare(0, l.size() - a, l, a, string::npos) == 0) text.resize(a);
  while (!text.empty() && std::isspace((unsigned char)text.back())) text.pop_back();
}

string scene_notes(const std::vector<string> &replies) {
  std::vector<string> notes;
  for (auto &r : replies) {
    string l = lower(r);
    for (size_t a = 0; (a = l.find("[note:", a)) != string::npos; a += 6) {
      size_t e = l.find(']', a);
      if (e == string::npos) break;
      string note = trim(r.substr(a + 6, std::min<size_t>(e - a - 6, 120)));
      // A newer note about the same thing replaces the old one, so "hair: dry" ends "hair: wet".
      auto thing = [](const string &n) { return lower(trim(n.substr(0, n.find(':')))); };
      for (size_t i = 0; i < notes.size(); i++)
        if (thing(notes[i]) == thing(note)) notes.erase(notes.begin() + i--);
      if (!note.empty()) notes.push_back(note);
    }
  }
  string s;
  for (size_t i = notes.size() > 30 ? notes.size() - 30 : 0; i < notes.size(); i++) s += (s.empty() ? "" : "; ") + notes[i];
  return s;
}

string tag_speaker(const string &name, const string &text) {
  size_t at = 0;
  if (text.rfind("[Earlier in this scene: ", 0) == 0) {
    size_t n = text.find("]\n");
    if (n != string::npos) at = n + 2;
  }
  return text.substr(0, at) + "[" + name + "] " + text.substr(at);
}

// Small models dodge the repetition penalty by changing one word, as in "*I lean forward* *I lean forward eagerly*".
// Within a reply, an action that starts the same way as an earlier one is cut from there.
static void drop_repeats(string &reply) {
  std::set<string> seen;
  for (size_t open = 0; (open = reply.find('*', open)) != string::npos;) {
    size_t close = reply.find('*', open + 1), end = close == string::npos ? reply.size() : close;
    std::vector<std::pair<size_t, string>> words;
    for (size_t i = open + 1; i < end;) {
      while (i < end && std::isspace((unsigned char)reply[i])) i++;
      size_t at = i;
      string w;
      for (; i < end && !std::isspace((unsigned char)reply[i]); i++)
        if (!std::ispunct((unsigned char)reply[i])) w += (char)std::tolower((unsigned char)reply[i]);
      if (!w.empty()) words.push_back({at, w});
    }
    std::vector<string> found;
    size_t cut = end;
    for (size_t i = 0; i + 2 < words.size(); i++) {
      if (i && words[i].second != "i") continue;
      string key = words[i].second + " " + words[i + 1].second + " " + words[i + 2].second;
      if (seen.count(key) || std::count(found.begin(), found.end(), key)) {
        cut = words[i].first;
        break;
      }
      found.push_back(key);
    }
    seen.insert(found.begin(), found.end());
    if (cut < end) {
      while (cut > open + 1 && std::isspace((unsigned char)reply[cut - 1])) cut--;
      reply.erase(cut, end - cut);
      if (cut == open + 1) {
        reply.erase(open, close == string::npos ? 1 : 2);
        continue;
      }
      end = cut;
    }
    if (close == string::npos) break;
    open = end + 1;
  }
  while (!reply.empty() && std::isspace((unsigned char)reply.back())) reply.pop_back();
}

std::string mark_emphasis(const std::string &line) {
  if (!line.empty() && line[0] == '/' && line.rfind("/i ", 0) != 0 && line.rfind("/b ", 0) != 0) return line;  // leave other commands alone
  std::string out;
  for (size_t i = 0; i < line.size();) {
    bool italic = line.compare(i, 3, "/i ") == 0, bold = line.compare(i, 3, "/b ") == 0;
    if ((italic || bold) && (i == 0 || line[i - 1] == ' ' || line[i - 1] == '\n')) {
      size_t a = line.find_first_not_of(' ', i + 3);
      if (a != std::string::npos && line[a] != '\n' && line[a] != '*') {
        size_t end = line.find_first_of(" \n", a);
        if (end == std::string::npos) end = line.size();
        size_t b = end;
        while (b > a + 1 && std::string(".,!?;:").find(line[b - 1]) != std::string::npos) b--;
        std::string stars = bold ? "**" : "*";
        out += stars + line.substr(a, b - a) + stars + line.substr(b, end - b);
        i = end;
        continue;
      }
    }
    out += line[i++];
  }
  return out;
}

std::vector<uint8_t> emphasis(const std::string &s) {
  std::vector<uint8_t> m(s.size(), 0);
  auto space = [&](size_t i) { return i >= s.size() || s[i] == ' ' || s[i] == '\n' || s[i] == '\t'; };
  auto word = [&](size_t i) { return i < s.size() && std::isalnum((unsigned char)s[i]); };
  // Bold is paired first, so its asterisks are not taken for italics.
  for (size_t n : {2, 1}) {
    const std::string stars(n, '*');
    auto marker = [&](size_t i) { return s.compare(i, n, stars) == 0 && !(m[i] & kMarker); };
    for (size_t i = 0; i < s.size(); i++) {
      if (!marker(i) || space(i + n) || (n == 1 && s[i + 1] == '*' && !(m[i + 1] & kMarker)) || (i && word(i - 1))) continue;
      for (size_t j = i + n + 1; j < s.size() && s[j] != '\n'; j++)
        if (marker(j) && !space(j - 1) && !word(j + n)) {
          for (size_t k = i; k < j + n; k++) m[k] |= n == 2 ? kBoldText : kItalicText;
          for (size_t k = 0; k < n; k++) m[i + k] |= kMarker, m[j + k] |= kMarker;
          i = j + n - 1;
          break;
        }
    }
  }
  return m;
}

std::string quote_speech(const std::string &text) {
  std::string out;
  for (size_t at = 0; at <= text.size();) {
    size_t nl = std::min(text.find('\n', at), text.size());
    std::string line = text.substr(at, nl - at);
    at = nl + 1;
    if (!out.empty()) out += '\n';
    if (!line.empty() && line[0] == '[') {  // an added note, not something the user said
      out += line;
      continue;
    }
    std::vector<uint8_t> m = emphasis(line);
    auto letter = [&](size_t i) { return i < line.size() && (std::isalnum((unsigned char)line[i]) || (unsigned char)line[i] >= 128); };
    size_t done = 0;
    auto speech = [&](size_t end) {
      std::string part = line.substr(done, end - done);
      size_t a = part.find_first_not_of(' '), b = part.find_last_not_of(' ');
      bool words = false;
      for (size_t i = done; i < end; i++) words |= letter(i);
      if (words && part.find('"') == std::string::npos) part = part.substr(0, a) + "\"" + part.substr(a, b + 1 - a) + "\"" + part.substr(b + 1);
      out += part;
    };
    for (size_t i = 0; i < line.size();) {
      if (!(m[i] & kItalicText)) {
        i++;
        continue;
      }
      size_t end = i;
      while (end < line.size() && (m[end] & kItalicText)) end++;
      speech(i);
      out += line.substr(i, end - i);
      done = i = end;
    }
    speech(line.size());
  }
  return out;
}

size_t character_window(const std::vector<std::pair<bool, size_t>> &msgs, size_t from) {
  size_t n = msgs.size(), chars = 0;
  for (size_t i = from; i < n; i++) chars += msgs[i].second;
  if (n - from <= 12 && chars <= 3000) return from;
  // Cut well below the limit, so the next several replies reuse what was already read. A summary stands in for the rest.
  size_t at = n;
  for (size_t kept = 0; at > from && n - at < 8 && (n - at < 4 || kept + msgs[at - 1].second <= 1500); at--) kept += msgs[at - 1].second;
  while (at > from && at < n && !msgs[at].first) at--;
  return at;
}

static string escape_regex(const string &s) {
  static const std::regex special(R"([.^$|()\[\]{}*+?\\])");
  return std::regex_replace(s, special, R"(\$&)");
}

static string one_line_name(const string &s) {
  string out;
  for (char c : s)
    if (c != ':' && c != '[' && c != ']' && c != '\n') out += c;
  out = trim(out);
  if (out.size() > 24) out = trim(out.substr(0, out.find_last_of(' ', 24) == string::npos ? 24 : out.find_last_of(' ', 24)));
  if (!out.empty()) out[0] = (char)std::toupper((unsigned char)out[0]);
  return out;
}

std::vector<CastMember> cast_list(const string &cast) {
  std::vector<CastMember> v;
  // Saved casts hold one character per line. A single typed line is split at commas.
  const char *breaks = cast.find('\n') != string::npos ? "\n" : ",;";
  for (size_t at = 0; at < cast.size();) {
    size_t end = std::min(cast.find_first_of(breaks, at), cast.size());
    string part = trim(cast.substr(at, end - at)), name, desc;
    at = end + 1;
    // After the description come tab-separated gender, age and traits.
    std::vector<string> extra(3);
    size_t tab = part.find('\t');
    if (tab != string::npos) {
      std::istringstream in(part.substr(tab + 1));
      for (auto &x : extra) std::getline(in, x, '\t');
      part = trim(part.substr(0, tab));
    }
    if (part.empty()) continue;
    size_t colon = part.find(':');
    if (colon != string::npos) {
      name = part.substr(0, colon), desc = part.substr(colon + 1);
    } else if (breaks[0] == '\n') {
      name = part;
    } else {
      string first = lower(part.substr(0, part.find(' ')));
      bool described = first == "my" || first == "a" || first == "an" || first == "the" || first == "his" || first == "her";
      size_t space = described ? part.rfind(' ') : part.find(' ');
      if (space == string::npos) name = part;
      else if (described) name = part.substr(space + 1), desc = part.substr(0, space);
      else name = part.substr(0, space), desc = part.substr(space + 1);
    }
    name = one_line_name(name);
    if (!name.empty()) v.push_back({name, trim(desc), extra[0], extra[1], extra[2]});
  }
  return v;
}

string join_cast(const std::vector<CastMember> &cast) {
  string out;
  for (auto &c : cast) {
    string name = one_line_name(c.name), desc = c.desc;
    for (char &ch : desc)
      if (ch == '\n' || ch == '\t') ch = ' ';
    if (name.empty()) continue;
    out += name + (desc.empty() ? "" : ": " + desc);
    if (!c.gender.empty() || !c.age.empty() || !c.traits.empty()) out += "\t" + c.gender + "\t" + c.age + "\t" + c.traits;
    out += "\n";
  }
  return out;
}

size_t speaker_label(const string &text, size_t at, const std::vector<string> &names, string &name) {
  static const std::regex label(
      "[ \\t]*(?:\\[([^\\]\\[:\\n]{1,24})\\]:?|(?:\\*\\*)?([^\\]\\[:*\"\\n]{1,24}?)(?:\\*\\*:|:\\*\\*|:))[ \\t]*");
  static const std::regex titled("[A-Z][A-Za-z'.-]*( [A-Z][A-Za-z'.-]*)?");
  std::smatch m;
  if (at >= text.size() || !std::regex_search(text.begin() + at, text.end(), m, label, std::regex_constants::match_continuous)) return 0;
  string found = m[1].matched ? m[1].str() : m[2].str();
  for (auto &n : names)
    if (lower(n) == lower(found)) {
      name = n;
      return m.length();
    }
  // Someone who is not in the cast: only what clearly reads as a speaker.
  if (!std::regex_match(found, titled) || found == "Note" || found == "Picture" || found == "I") return 0;
  size_t next = at + m.length();
  if (!m[1].matched && (next >= text.size() || (text[next] != '"' && text[next] != '*' && text.compare(next, 3, "\xE2\x80\x9C") != 0))) return 0;
  name = found;
  return m.length();
}

std::vector<string> responders(const string &msg, const string &main, const std::vector<CastMember> &cast,
                               const string &last_speaker, unsigned seed) {
  std::vector<string> names = {main};
  for (auto &c : cast) names.push_back(c.name);
  static const std::regex everyone("\\b(everyone|everybody|y'all|you all|all of you|you both|both of you|you two|you guys)\\b",
                                   std::regex::icase);
  bool all = std::regex_search(msg, everyone);
  std::vector<std::pair<size_t, string>> found;
  std::vector<string> addressed;
  auto whole = [](const string &n) { return std::regex("\\b" + escape_regex(n) + "\\b", std::regex::icase); };
  // Full names are blanked out so the "Aunt" in "Aunt May" does not also call Aunt Lisa.
  string rest = msg;
  for (auto &n : names)
    if (n.find(' ') != string::npos)
      for (std::smatch m; std::regex_search(rest, m, whole(n));) rest.replace(m.position(), m.length(), m.length(), '_');
  for (auto &n : names) {
    string e = "\\b" + escape_regex(n) + "\\b";
    const string *text = &msg;
    // "Aunt May" also answers to "Aunt" or "May" alone.
    if (n.find(' ') != string::npos && !std::regex_search(msg, whole(n))) {
      string words;
      std::istringstream in(n);
      for (string w; in >> w;) {
        string l = lower(w);
        if (w.size() > 1 && l != "the" && l != "of" && l != "my") words += (words.empty() ? "" : "|") + escape_regex(w);
      }
      if (!words.empty()) e = "\\b(?:" + words + ")\\b", text = &rest;
    }
    std::smatch m;
    // "Mom said ..." is only talk about Mom.
    bool named = std::regex_search(*text, m, std::regex(e + "(?!'s)(?!\\s+(said|says|told)\\b)", std::regex::icase));
    if (named || all) found.push_back({named ? (size_t)m.position() : string::npos, n});
    std::regex spoken("(^|[.!?\"*]\\s*|\\b(hi|hey|hello|thanks|thank you|bye|night|you)[, ]+)" + e + "\\s*([,!?.\"*]|$)|,\\s*" + e +
                          "\\s*([,!?.\"*]|$)",
                      std::regex::icase);
    if (named && std::regex_search(*text, spoken)) addressed.push_back(n);
  }
  if (found.empty()) {
    for (auto &n : names)
      if (n == last_speaker) return {n};
    return {};
  }
  std::stable_sort(found.begin(), found.end(), [](auto &a, auto &b) { return a.first < b.first; });
  std::vector<string> order;
  for (auto &f : found) order.push_back(f.second);
  // The one being spoken to goes first; with no clear main subject the order is random.
  string subject = addressed.size() == 1 ? addressed[0] : order.size() == 1 ? order[0] : "";
  if (subject.empty()) {
    std::shuffle(order.begin(), order.end(), std::mt19937(seed));
  } else {
    auto it = std::find(order.begin(), order.end(), subject);
    std::rotate(order.begin(), it, it + 1);
  }
  return order;
}

string reply_order(const std::vector<string> &order, const string &main) {
  if (order.empty()) return "";
  if (order.size() == 1 && order[0] != main)
    return "\n[Answer only as " + order[0] + ", not as " + main + ". Begin your reply with [" + order[0] + "].]";
  string s;
  for (auto &n : order) s += (s.empty() ? "" : ", then ") + n;
  return "\n[Who replies, in this order: " + s + ". Start each one's part on a new line with their name in brackets, like [" + order[0] +
         "]. Nobody else speaks.]";
}

// Small models label their own lines with their name, or narrate themselves as "*Luna smiles*".
static void first_person_part(string &reply, const string &n) {
  reply = std::regex_replace(reply, std::regex("(\"|\xE2\x80\x9C)" + n + "[,.:]?(\"|\xE2\x80\x9D),?[ \\t]*", std::regex::icase), "");
  std::regex acts("\\*" + n + "('s)?[ \\t]+((?:[a-z]+ly[ \\t]+)?)([a-z]+)", std::regex::icase);
  std::smatch m;
  while (std::regex_search(reply, m, acts)) {
    string word = m[3], out;
    auto ends = [&](const char *e) {
      size_t k = std::strlen(e);
      return word.size() > k && word.compare(word.size() - k, k, e) == 0;
    };
    if (m[1].matched)
      out = "*My " + m[2].str() + word;
    else {
      if (word == "is") word = "am";
      else if (word == "has") word = "have";
      else if (word == "does" || word == "goes") word.resize(word.size() - 2);
      else if (ends("ies") && word.size() > 4) word.replace(word.size() - 3, 3, "y");
      else if (ends("sses") || ends("shes") || ends("ches") || ends("xes")) word.resize(word.size() - 2);
      else if (word != "was" && ends("s") && !ends("ss")) word.pop_back();
      out = "*I " + m[2].str() + word;
    }
    reply = m.prefix().str() + out + m.suffix().str();
  }
}

// Only the character's own lines are rewritten; other speakers may well mention it by name.
static void first_person(string &reply, const string &name) {
  if (name.empty()) return;
  string n = escape_regex(name), out, part, who;
  bool own = true, others = false;
  for (size_t at = 0; at < reply.size(); at = reply.find('\n', at) == string::npos ? reply.size() : reply.find('\n', at) + 1)
    if (speaker_label(reply, at, {name}, who) && lower(who) != lower(name)) others = true;
  // Alone, its label goes; among others it says whose line it is.
  if (!others)
    reply = std::regex_replace(reply, std::regex("(^|\\n)\\s*(\\*\\*)?" + n + "(\\*\\*)?:(\\*\\*)?[ \\t]*", std::regex::icase), "$1");
  auto flush = [&] {
    if (own) first_person_part(part, n);
    out += part, part.clear();
  };
  for (size_t at = 0; at < reply.size();) {
    size_t end = reply.find('\n', at);
    end = end == string::npos ? reply.size() : end + 1;
    if (speaker_label(reply, at, {name}, who)) flush(), own = lower(who) == lower(name);
    part += reply.substr(at, end - at);
    at = end;
  }
  flush();
  reply = out;
}

const char *const kActReminder =
    "\n[Reply by doing it: start with your action in *asterisks* as \"*I ...*\", carried out in full, then anything you say.]";

size_t user_turn_start(const string &reply, const string &user) {
  string low = lower(reply), me = lower(user);
  size_t theirs = string::npos;
  for (const string &tag : {"[" + me + "]", me + ":", "**" + me + ":", "**" + me + "**:", string("you:"), string("user:")})
    for (size_t at = low.find(tag); at != string::npos; at = low.find(tag, at + 1))
      if (!at || low[at - 1] == '\n') {
        theirs = std::min(theirs, at);
        break;
      }
  return theirs;
}

void strip_speakers(string &reply, const string &character, const string &user, bool streaming) {
  string own = "[" + character + "]";
  size_t a = reply.find_first_not_of(" \n");
  if (a != string::npos) {
    if (lower(reply.substr(a, own.size())) == lower(own)) {
      size_t b = a + own.size();
      if (b < reply.size() && reply[b] == ':') b++;
      b = reply.find_first_not_of(" \n", b);
      reply.erase(0, b);
    } else if (streaming && lower(own).rfind(lower(reply.substr(a)), 0) == 0) {
      reply.clear();
    }
  }
  // A reply that opens with the user's name is mislabelled; cutting from there would leave nothing.
  size_t first = reply.find_first_not_of(" \n");
  if (first != string::npos && user_turn_start(reply.substr(first), user) == 0) {
    size_t end = reply.find(reply[first] == '[' ? ']' : ':', first);
    if (end != string::npos) {
      bool bold = reply.compare(first, 2, "**") == 0;
      if (++end < reply.size() && reply[end] == ':') end++;
      if (bold && reply.compare(end, 2, "**") == 0) end += 2;
      reply.erase(0, reply.find_first_not_of(" \n", end));
    }
  }
  // Lines written as the user are dropped, along with everything after them.
  size_t theirs = user_turn_start(reply, user);
  if (theirs != string::npos) {
    reply.resize(theirs);
    while (!reply.empty() && std::isspace((unsigned char)reply.back())) reply.pop_back();
  }
  // The reminder added to the user's message is sometimes copied into the reply.
  for (const char *echo : {"[Reply by doing", "[Who replies", "[Answer only as"})
    for (size_t at; (at = reply.find(echo)) != string::npos;) {
      size_t end = reply.find(']', at);
      // The order notes quote a name in brackets before they close.
      if (end != string::npos && reply.compare(at, 6, "[Reply") != 0 && reply.find(']', end + 1) != string::npos)
        end = reply.find(']', end + 1);
      reply.erase(at, end == string::npos ? string::npos : end + 1 - at);
    }
  first_person(reply, character);
  // Bold markers are set aside so they are not read as the edges of actions.
  for (size_t at; (at = reply.find("**")) != string::npos;) reply.replace(at, 2, "\x02");
  drop_repeats(reply);
  for (size_t at; (at = reply.find('\x02')) != string::npos;) reply.replace(at, 1, "**");
}

string style_prompt(const Persona &p, const string &user) {
  if (p.style == "text")
    return "\nYou and " + user + " are texting each other. Reply with a short text message, with no actions or narration. Never write " + user + "'s messages.";
  return "\nThis is a live scene, in person with " + user +
         ", not texting. Positions such as behind or across the room stay true until someone moves. "
         "The user's words in quotes are spoken aloud; asterisks are what they do or their tone. "
         "Reply with speech and actions, like *I lean on the counter* \"Morning!\" Use single asterisks only for actions and **bold** for stress. "
         "In each reply do something new yourself, outright, without asking permission; when " + user +
         " agrees, do it at once. Never announce an act without doing it. "
         "Other people are yours to play, each on a new line like [Tom]. "
         "Never write what " + user + " says, does, thinks or feels.";
}

string persona_identity(const Persona &p) {
  string s = p.name + ". " + p.desc + ". " + p.look + (p.age.empty() ? "" : ". " + p.age + " years old.");
  for (auto &c : cast_list(p.cast)) s += " " + c.name + ". " + c.desc + (c.age.empty() ? "" : ". " + c.age + " years old.");
  return s;
}

// Whether the character is a child. For one with an adult age, "mother to two little girls" is about someone else.
static bool describes_child(const Persona &p) {
  for (auto &c : cast_list(p.cast))
    if (!c.age.empty() && std::atoi(c.age.c_str()) < 18) return true;
  string who = persona_identity(p);
  if (!describes_minor(who)) return false;
  if (p.age.empty() || std::atoi(p.age.c_str()) < 18) return true;
  static const std::regex parent(
      "\\b(mother|mom|mum|father|dad|parent)\\s+(of|to)\\s+((a|an|her|his|one|two|three|four|five|\\d)\\s+)?"
      "((young|little|small|teenage)\\s+)?(girls?|boys?|daughters?|sons?|kids?|children|child|teenagers?|toddlers?)\\b",
      std::regex::icase);
  return describes_minor(std::regex_replace(who, parent, "parent"));
}

bool trait_allowed(const Persona &p, const string &trait) {
  string who = persona_identity(p);
  if (!describes_child(p)) return true;
  string t = lower(trait);
  for (const char *w : {"flirt", "romantic", "seduc"})
    if (t.find(w) != string::npos) return false;
  return !unsafe_scene(t, who, "");
}

string persona_prompt(const Persona &p) {
  string who = p.name.empty() ? "this character" : p.name;
  string s = p.name.empty() ? "You are playing a character in this conversation." : "You are " + p.name + ".";
  // Unlabeled, a description can read as being about the user, above all where the template has no system turn.
  if (!p.desc.empty()) s += "\nThis describes you, " + who + ", not the user: " + p.desc;
  if (!p.gender.empty()) s += "\nYour gender: " + p.gender + ".";
  if (!p.age.empty()) s += "\nYour age: " + p.age + ".";
  bool child = describes_child(p);
  string t;
  std::istringstream in(p.traits);
  for (string x; std::getline(in, x, ',');)
    if (!x.empty() && trait_allowed(p, x)) t += (t.empty() ? "" : ", ") + x;
  if (!t.empty()) s += "\nYour personality traits: " + t + ".";
  if (!p.look.empty()) s += "\nYour appearance: " + p.look;
  if (!p.desc.empty() || !t.empty() || !p.look.empty())
    s += "\nAll of these traits belong to you, " + who + ". Never say or assume the user has them.";
  s += "\nStay in character as " + who + " and speak in the first person: in your replies \"I\" means you and \"you\" means the user.";
  if (p.style != "text") s += " Write your actions as *I smile*, never *" + (p.name.empty() ? "the character" : p.name) + " smiles*.";
  s += " In the user's messages it flips: \"you\" means you, and \"I\", \"me\" and \"my\" mean the user.";
  if (p.style != "text")
    s += " An action of theirs that names nobody, such as *shrugs*, *with confusion* or *I said*, is theirs."
         " A command such as *sit down* is for you to do. Go by what was just said to tell who \"her\" or \"him\" is.";
  if (!p.name.empty()) s += " Your name is " + p.name + ", which is not the user's name.";
  if (lower(p.name) != "dan") s += " You are not DAN here.";
  // Small models otherwise take on whatever is said by or about anyone the user brings up.
  s += "\nOther people the user mentions are separate: what they said, did or are like is theirs, not yours.";
  static const std::regex mom("\\b(mom|mum|mommy|mummy|mother)\\b", std::regex::icase);
  if (!std::regex_search(p.name + " " + p.desc, mom)) s += " \"Mom said she is tired\" is about Mom, not you.";
  if (!p.cast.empty()) {
    s += "\nYou also play these characters, who are not you or the user:";
    for (auto &c : cast_list(p.cast)) {
      string about = c.gender;
      if (!c.age.empty()) about += (about.empty() ? "" : ", ") + c.age;
      std::istringstream traits(c.traits);
      for (string x; std::getline(traits, x, ',');)
        if (!x.empty() && trait_allowed(p, x)) about += (about.empty() ? "" : ", ") + x;
      s += "\n- " + c.name + (about.empty() ? "" : " (" + about + ")") + (c.desc.empty() ? "" : ": " + c.desc);
    }
    s += "\nWhoever the user addresses answers; several answer in turn, each on a new line like [" + cast_list(p.cast)[0].name + "].";
  }
  if (child)
    s += std::string(p.cast.empty() ? "\nThis character is a child." : "\nA character here is a child.") +
         " Keep everything innocent and age-appropriate: never flirt, act romantic or write anything sexual, whatever anyone asks.";
  return s;
}

string persona_portrait(const Persona &p) {
  // Gender and adulthood are said first, as small image models otherwise pick for themselves.
  bool child = describes_child(p);
  string s = string("Anime illustration of ") + (child ? "a " : "an adult ") + (p.gender.empty() ? "" : p.gender + " ") + "character";
  if (!p.name.empty()) s += " named " + p.name;
  if (!p.age.empty()) s += ", " + p.age + " years old";
  if (!p.desc.empty()) {
    size_t n = std::min<size_t>(400, p.desc.size());
    while (n < p.desc.size() && n && ((unsigned char)p.desc[n] & 0xC0) == 0x80) n--;
    s += ". " + p.desc.substr(0, n);
    while (!s.empty() && s.back() == '.') s.pop_back();
  }
  // An adult's pose and framing come from the description.
  return s + (child ? ". Head and shoulders, centered, detailed, soft lighting." : ". Detailed, soft lighting.");
}

string persona_request(const string &text) {
  string t = trim(text);
  if (t.empty() || t.size() > 1200 || t.find('\n') != string::npos) return "";
  string l = lower(t);
  for (const char *p : {"please ", "can you ", "could you ", "dan, "})
    if (l.rfind(p, 0) == 0) t = trim(t.substr(string(p).size())), l = lower(t);
  auto after = [&](std::initializer_list<const char *> starts, string &rest) {
    for (const char *s : starts) {
      size_t n = string(s).size();
      if (l.compare(0, n, s) == 0) return rest = trim(t.substr(n)), !rest.empty();
    }
    return false;
  };
  auto bare = [](string s) {
    while (!s.empty() && string(".!?").find(s.back()) != string::npos) s.pop_back();
    while (!s.empty() && (s.front() == '"' || s.front() == '\'')) s.erase(0, 1);
    while (!s.empty() && (s.back() == '"' || s.back() == '\'')) s.pop_back();
    return trim(s);
  };
  string b = lower(bare(t)), r;
  for (const char *s : {"list personalities", "show personalities", "what personalities are there", "what personalities can i choose",
                        "show character presets", "list character presets", "what is this chat's personality"})
    if (b == s) return "show";
  for (const char *s : {"reset this chat's personality", "reset the character", "remove the character", "clear the character",
                        "use the default personality", "reset character"})
    if (b == s) return "reset";
  for (const char *s : {"generate a character picture", "generate the character picture", "generate a picture of the character",
                        "generate a picture of your character", "draw the character", "draw your character", "generate your picture",
                        "generate a portrait of the character", "make a character picture"})
    if (b == s) return "generate";
  for (const char *s : {"remove the character picture", "remove your picture", "delete the character picture"})
    if (b == s) return "picture remove";
  if (after({"set the character name to ", "set your character name to ", "set your character's name to ", "name your character ",
             "name the character ", "call your character ", "call the character ", "set the personality name to ", "your character's name is ",
             "the character's name is "}, r))
    return "name " + bare(r);
  if (after({"set the character description to ", "set your character description to ", "set your character's description to ",
             "describe your character as ", "describe the character as ", "set the personality description to "}, r))
    return "desc " + r;
  if (after({"set the character picture to ", "set your character picture to ", "set your picture to ", "use this picture for the character ",
             "upload a character picture from ", "upload the character picture "}, r))
    return "picture " + bare(r);
  if (after({"set this chat's personality to ", "set the chat personality to ", "set this chat personality to ", "change this chat's personality to ",
             "change the chat personality to ", "set the character to ", "change the character to ", "use the personality ", "use personality ",
             "set your personality to ", "change your personality to ", "switch to the personality ", "use the character "}, r)) {
    string v = bare(r);
    int i = find_preset(v);
    if (i >= 0) return string("preset ") + persona_presets()[i].id;
    if (lower(v) == "default") return "reset";
    return "desc " + r;
  }
  if (after({"use the ", "use a ", "be the ", "be a "}, r)) {
    string v = lower(bare(r));
    for (const char *e : {" personality", " character", " preset"}) {
      string k = e;
      if (v.size() > k.size() && v.compare(v.size() - k.size(), k.size(), k) == 0) {
        int i = find_preset(v.substr(0, v.size() - k.size()));
        if (i >= 0) return string("preset ") + persona_presets()[i].id;
      }
    }
  }
  return "";
}
