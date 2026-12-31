#pragma once
#include <cstdint>
#include <string>
#include <vector>

// The character a chat-only chat plays.
struct Persona {
  std::string preset, name, desc;
  std::string traits;  // comma-separated personality traits
  std::string gender;  // "male", "female" or "" for unset
  std::string age;     // in years, or "" for unset
  std::string look;  // cached description of the picture
  std::string style;  // "text" for text messages, "" for a live scene
  std::string cast;   // other characters the AI also plays
  std::string bot;    // what the AI is called in a regular chat
  std::string summary;  // what happened in the messages that are no longer read
  int summarized = 0;   // how many messages the summary covers
  bool drawn = false;  // the picture was drawn from the description, so it is not described again
  bool empty() const { return name.empty() && desc.empty() && cast.empty(); }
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
// Everything that says who the character is, for the child checks. A set age can mark a child but never
// overrides a description that does.
std::string persona_identity(const Persona &p);
// Asks the model to jot down lasting details as they happen, so old messages need not be read again.
extern const char *const kNotePrompt;
// Removes [Note: ...] tags from a reply for showing or speaking it.
void strip_notes(std::string &text, bool streaming = false);
// The newest few distinct notes saved in these replies, or "".
std::string scene_notes(const std::vector<std::string> &replies);
// Puts "[name] " before a user's message, after any earlier-scene notes.
std::string tag_speaker(const std::string &name, const std::string &text);
// How the chat is played: a live scene or text messages.
std::string style_prompt(const Persona &p, const std::string &user);
// The other characters the AI plays, as saved in Persona::cast ("Name: description" lines) or typed with commas.
struct CastMember {
  std::string name, desc, gender, age, traits;
};
std::vector<CastMember> cast_list(const std::string &cast);
std::string join_cast(const std::vector<CastMember> &cast);
// The length of a speaker label such as "[Mom]" or "Mom:" at `at`, or 0. `names` are the known speakers.
size_t speaker_label(const std::string &text, size_t at, const std::vector<std::string> &names, std::string &name);
// Who should answer a message, in order. Empty when nothing says who.
std::vector<std::string> responders(const std::string &msg, const std::string &main, const std::vector<CastMember> &cast,
                                    const std::string &last_speaker, unsigned seed);
// The instruction added to the user's message for that order.
std::string reply_order(const std::vector<std::string> &order, const std::string &main);
// Where a reply starts writing the user's turn, or npos. Everything from there is hidden.
size_t user_turn_start(const std::string &reply, const std::string &user);
// Removes the character's own tag from the start of a reply, and any lines it wrote for the user.
void strip_speakers(std::string &reply, const std::string &character, const std::string &user, bool streaming = false);
// Where a character chat's prompt should start, given (is the user's, length) for each message and where it starts now.
size_t character_window(const std::vector<std::pair<bool, size_t>> &msgs, size_t from);
// Appended to the user's latest message in a live scene so the character acts instead of only talking.
extern const char *const kActReminder;
// The user's message as the model reads it: words outside asterisks are put in quotes as speech.
std::string quote_speech(const std::string &text);
// Turns "/i word" in a message into "*word*" and "/b word" into "**word**".
std::string mark_emphasis(const std::string &line);
// How each byte of a message is drawn: *italics* and **bold**, with the asterisks hidden.
enum : uint8_t { kItalicText = 1, kBoldText = 2, kMarker = 4 };
std::vector<uint8_t> emphasis(const std::string &s);
// The system prompt text that keeps the AI in character.
std::string persona_prompt(const Persona &p);
// The prompt for drawing the character's picture.
std::string persona_portrait(const Persona &p);
// Whether a personality trait fits the character; romantic and sexual ones never fit a child.
bool trait_allowed(const Persona &p, const std::string &trait);
// The /persona arguments for a plain-text request, or "".
std::string persona_request(const std::string &text);
