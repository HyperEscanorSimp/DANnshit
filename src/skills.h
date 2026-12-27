#pragma once
#include <string>
#include <vector>

struct Skill {
  std::string name;
  std::string when;  // words that make this skill relevant
  std::string text;  // the instructions
  bool on = false;
};

// Reusable instruction files kept in the config folder.
struct Skills {
  std::string dir;
  std::vector<Skill> list;

  void load(const std::string &config_dir);
  Skill *find(const std::string &name);
  // Creates or replaces a skill. Returns "" or an error.
  std::string put(const Skill &s);
  bool remove(const std::string &name);
  std::string path(const std::string &name) const { return dir + "/" + name + ".md"; }
  // The enabled skill that best matches a message, or nullptr.
  const Skill *relevant(const std::string &message) const;
};

constexpr size_t kMaxSkill = 2000;
// The skill named in "use the <name> skill", or "".
std::string skill_request(const std::string &text);
