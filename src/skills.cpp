#include "skills.h"

#include "store.h"

#include <algorithm>
#include <cctype>
#include <cstdio>
#include <filesystem>
#include <fstream>
#include <set>
#include <sys/stat.h>

namespace fs = std::filesystem;
using std::string;

static bool good_name(const string &n) {
  if (n.empty() || n.size() > 32 || n[0] == '-') return false;
  for (unsigned char c : n)
    if (!std::isalnum(c) && c != '-' && c != '_') return false;
  return true;
}

static std::vector<string> words(const string &s) {
  std::vector<string> v;
  string w;
  for (unsigned char c : lower(s) + " ") {
    if (std::isalnum(c) || c >= 0x80) w += (char)c;
    else if (!w.empty()) v.push_back(w), w.clear();
  }
  return v;
}

static string stem(string w) {
  if (w.size() > 4 && w.back() == 's' && w[w.size() - 2] != 's') w.pop_back();
  return w;
}

void Skills::load(const string &config_dir) {
  dir = config_dir + "/skills";
  list.clear();
  std::error_code ec;
  for (fs::directory_iterator it(dir, ec), end; !ec && it != end; it.increment(ec)) {
    if (it->path().extension() != ".md" || it->is_symlink(ec) || !it->is_regular_file(ec)) continue;
    Skill s;
    s.name = it->path().stem().string();
    if (!good_name(s.name)) continue;
    std::ifstream f(it->path());
    string l, body;
    bool head = true;
    while (std::getline(f, l)) {
      if (head) {
        string k = lower(trim(l));
        if (k.rfind("enabled:", 0) == 0) {
          string v = trim(k.substr(8));
          s.on = v == "yes" || v == "on" || v == "true" || v == "1";
          continue;
        }
        if (k.rfind("when:", 0) == 0) {
          s.when = trim(trim(l).substr(5));
          continue;
        }
        head = false;
      }
      if (body.size() <= kMaxSkill) body += l + "\n";
    }
    s.text = trim(body).substr(0, kMaxSkill);
    if (!s.text.empty()) list.push_back(std::move(s));
  }
  std::sort(list.begin(), list.end(), [](const Skill &a, const Skill &b) { return a.name < b.name; });
}

Skill *Skills::find(const string &name) {
  string n = lower(trim(name));
  for (auto &s : list)
    if (s.name == n) return &s;
  return nullptr;
}

string Skills::put(const Skill &in) {
  Skill s = in;
  s.name = lower(trim(s.name));
  s.text = trim(s.text);
  s.when = trim(s.when);
  if (!good_name(s.name)) return "Name the skill with letters, digits, - or _.";
  for (const char *r : {"new", "edit", "when", "on", "off", "use", "auto", "none", "show", "open", "delete", "remove", "list", "reload"})
    if (s.name == r) return "Choose another skill name.";
  if (s.text.empty()) return "Give the skill some instructions.";
  if (s.text.size() > kMaxSkill) return "Keep a skill under " + std::to_string(kMaxSkill) + " characters so replies stay fast.";
  if (!find(s.name) && list.size() >= 50) return "You can keep at most 50 skills.";
  for (char &c : s.when)
    if (c == '\n' || c == '\r') c = ' ';
  std::error_code ec;
  fs::create_directories(dir, ec);
  string p = path(s.name);
  {
    std::ofstream f(p + ".tmp", std::ios::trunc);
    f << "enabled: " << (s.on ? "yes" : "no") << "\nwhen: " << s.when << "\n\n" << s.text << "\n";
  }
  chmod((p + ".tmp").c_str(), 0600);
  if (std::rename((p + ".tmp").c_str(), p.c_str()) != 0) return "Could not save the skill.";
  load(fs::path(dir).parent_path().string());
  return "";
}

bool Skills::remove(const string &name) {
  Skill *s = find(name);
  if (!s) return false;
  std::remove(path(s->name).c_str());
  load(fs::path(dir).parent_path().string());
  return true;
}

const Skill *Skills::relevant(const string &message) const {
  std::set<string> have;
  for (auto &w : words(message)) have.insert(stem(w));
  string l = " " + lower(message) + " ";
  const Skill *best = nullptr;
  int top = 0;
  for (auto &s : list) {
    if (!s.on) continue;
    int score = 0;
    std::set<string> keys;
    for (auto &w : words(s.name))
      if (w.size() >= 3) keys.insert(stem(w));
    size_t a = 0;
    while (a <= s.when.size()) {
      size_t b = s.when.find(',', a);
      string k = lower(trim(s.when.substr(a, b == string::npos ? string::npos : b - a)));
      if (!k.empty()) {
        auto ws = words(k);
        if (ws.size() == 1) keys.insert(stem(ws[0]));
        else if (ws.size() > 1 && l.find(k) != string::npos) score += 2;
      }
      if (b == string::npos) break;
      a = b + 1;
    }
    for (auto &k : keys) score += have.count(k);
    if (score > top) top = score, best = &s;
  }
  return best;
}

string skill_request(const string &text) {
  string l = lower(trim(text));
  while (!l.empty() && string(".!?").find(l.back()) != string::npos) l.pop_back();
  for (const char *p : {"please ", "can you ", "could you "})
    if (l.rfind(p, 0) == 0) l.erase(0, string(p).size());
  for (const char *p : {"use skill ", "load skill ", "use the skill ", "load the skill "})
    if (l.rfind(p, 0) == 0) {
      string n = trim(l.substr(string(p).size()));
      return good_name(n) ? n : "";
    }
  for (const char *p : {"use the ", "load the ", "use my ", "use ", "load "}) {
    string k = p, tail = " skill";
    if (l.rfind(k, 0) == 0 && l.size() > k.size() + tail.size() && l.compare(l.size() - tail.size(), tail.size(), tail) == 0) {
      string n = trim(l.substr(k.size(), l.size() - k.size() - tail.size()));
      return good_name(n) ? n : "";
    }
  }
  return "";
}
