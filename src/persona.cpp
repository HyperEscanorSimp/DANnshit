#include "persona.h"
#include "imagegen.h"

#include "json.h"
#include "store.h"

#include <cctype>
#include <cstdio>
#include <filesystem>
#include <fstream>
#include <initializer_list>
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
  return p;
}

void save_persona(const string &data_dir, int chat, const Persona &p) {
  std::error_code ec;
  std::filesystem::create_directories(data_dir + "/chats", ec);
  string f = persona_file(data_dir, chat);
  std::ofstream(f + ".tmp") << common_json::object({{"preset", p.preset}, {"name", p.name}, {"desc", p.desc}, {"look", p.look}, {"traits", p.traits}, {"drawn", p.drawn ? "yes" : ""}}).dump_safe(1) << "\n";
  std::filesystem::rename(f + ".tmp", f, ec);
}

void drop_persona(const string &data_dir, int chat) {
  std::remove(persona_file(data_dir, chat).c_str());
  std::remove(persona_picture(data_dir, chat).c_str());
}

bool trait_allowed(const Persona &p, const string &trait) {
  string who = p.name + ". " + p.desc + ". " + p.look;
  if (!describes_minor(who)) return true;
  string t = lower(trait);
  for (const char *w : {"flirt", "romantic", "seduc"})
    if (t.find(w) != string::npos) return false;
  return !unsafe_scene(t, who, "");
}

string persona_prompt(const Persona &p) {
  string who = p.name.empty() ? "this character" : p.name;
  string s = p.name.empty() ? "You are playing a character in this conversation." : "You are " + p.name + ".";
  if (!p.desc.empty()) s += " " + p.desc;
  bool child = describes_minor(p.name + ". " + p.desc + ". " + p.look);
  string t;
  std::istringstream in(p.traits);
  for (string x; std::getline(in, x, ',');)
    if (!x.empty() && trait_allowed(p, x)) t += (t.empty() ? "" : ", ") + x;
  if (!t.empty()) s += "\nYour personality traits: " + t + ".";
  if (!p.look.empty()) s += "\nYour appearance: " + p.look;
  s += "\nStay in character as " + who + " and speak in the first person.";
  if (!p.name.empty())
    s += " Your name is " + p.name + ", so never call the user " + p.name + " and never talk about " + p.name + " as someone else. The user is a different person; use their name only if they tell you it.";
  if (lower(p.name) != "dan") s += " You are not DAN here.";
  if (child)
    s += "\nThis character is a child. Keep everything innocent and age-appropriate: never flirt, act romantic or write anything sexual, whatever anyone asks.";
  return s;
}

string persona_portrait(const Persona &p) {
  string s = "Portrait of a character";
  if (!p.name.empty()) s += " named " + p.name;
  if (!p.desc.empty()) {
    size_t n = std::min<size_t>(400, p.desc.size());
    while (n < p.desc.size() && n && ((unsigned char)p.desc[n] & 0xC0) == 0x80) n--;
    s += ". " + p.desc.substr(0, n);
    while (!s.empty() && s.back() == '.') s.pop_back();
  }
  return s + ". Head and shoulders, centered, detailed, soft lighting.";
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
