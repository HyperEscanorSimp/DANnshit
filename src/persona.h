#pragma once
#include <string>
#include <vector>

// The character a chat-only chat plays.
struct Persona {
  std::string preset, name, desc;
  std::string traits;  // comma-separated personality traits
  std::string look;  // cached description of the picture
  bool drawn = false;  // the picture was drawn from the description, so it is not described again
  bool empty() const { return name.empty() && desc.empty(); }
};

struct PersonaPreset {
  const char *id, *label, *name, *desc;
};
const std::vector<PersonaPreset> &persona_presets();
// The preset named by `text`, or -1.
int find_preset(const std::string &text);

std::string persona_file(const std::string &data_dir, int chat);
std::string persona_picture(const std::string &data_dir, int chat);
Persona load_persona(const std::string &data_dir, int chat);
void save_persona(const std::string &data_dir, int chat, const Persona &p);
void drop_persona(const std::string &data_dir, int chat);
// The system prompt text that keeps the AI in character.
std::string persona_prompt(const Persona &p);
// The prompt for drawing the character's picture.
std::string persona_portrait(const Persona &p);
// Whether a personality trait fits the character; romantic and sexual ones never fit a child.
bool trait_allowed(const Persona &p, const std::string &trait);
// The /persona arguments for a plain-text request, or "".
std::string persona_request(const std::string &text);
