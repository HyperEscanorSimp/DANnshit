#pragma once
#include <cstdint>
#include <cstdio>
#include <map>
#include <string>
#include <vector>

enum class Role { User, Assistant, Tool, Notice };

struct Message {
  Role role;
  std::string text;   // raw text sent to and received from the model
  size_t shown = 0;   // bytes of `view` revealed on screen
  std::string view;   // text drawn on screen
  uint32_t stamp = 0; // identifies this version of `view` for the chat layout
};

struct Config {
  std::string model;
  std::string format = "auto";
  int context = 4096;
  int max_tokens = 320;
  float temperature = 0.3f;
  int threads = 0;
  bool tools = true;
  bool think = false;
  std::map<std::string, std::string> extra;  // settings of optional features
  std::string get(const std::string &k, const std::string &def = "") const {
    auto it = extra.find(k);
    return it == extra.end() || it->second.empty() ? def : it->second;
  }
};

struct ChatInfo {
  int id = 0;
  std::string title;  // the chat's first message, or "" while it is empty
  bool plain = false;  // chat-only mode: no PC actions or tools
};

struct ChatHit {
  int chat = 0;
  size_t msg = 0, at = 0, len = 0;  // the match within that message's view
  std::string snippet;
};
// Finds `query` in the views of `msgs`. Every word must appear in the same message.
std::vector<ChatHit> find_in_chat(int chat, const std::vector<Message> &msgs, const std::string &query);

// The title a chat gets from its first message.
std::string chat_title(const std::string &text);

struct Store {
  std::string config_dir, data_dir;
  Config cfg;
  std::string personality, profile, user_profile;
  std::vector<std::string> memory;

  void init();
  ~Store();
  void save_config();
  void set_personality(const std::string &p);
  void set_profile(const std::string &p);
  void set_user_profile(const std::string &p);
  std::vector<Message> load_history();
  void append_history(const Message &m);
  bool quiet = false;  // skip saving history
  void clear_history();
  void close_history();
  std::FILE *hist = nullptr;
  int hist_chat = 0;
  std::vector<ChatInfo> chats;
  int chat = 1;  // the chat in use
  std::string chat_path(int id) const;
  std::vector<Message> load_chat(int id) const;
  void load_chats();
  void save_chats();
  bool plain_chat() const;
  void set_plain(bool on);
  // Starts a new empty chat and switches to it.
  int new_chat();
  bool open_chat(int id);
  // Deletes a chat. The last remaining chat is only cleared.
  bool delete_chat(int id);
  std::string current_title() const;
  bool remember(const std::string &fact);
  void save_memory();
};

extern const char *const kDefaultPersonality;
extern const char *const kDefaultProfile;
// Keeps the profile short so every prompt stays quick to process.
constexpr size_t kMaxProfile = 800;
// Whether text appears to contain a password, API key or token.
bool looks_secret(const std::string &text);
std::string trim(const std::string &s);
std::string lower(std::string s);
std::string expand_path(const std::string &p);
bool file_exists(const std::string &p);
// Returns a fact worth keeping if the user's message plainly states one.
std::string auto_memory(const std::string &msg);
