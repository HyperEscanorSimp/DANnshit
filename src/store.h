#pragma once
#include <string>
#include <vector>

enum class Role { User, Assistant, Tool, Notice };

struct Message {
  Role role;
  std::string text;   // raw text sent to and received from the model
  size_t shown = 0;   // bytes of `view` revealed in the crawl
  std::string view;   // text drawn in the crawl
};

struct Config {
  std::string model;
  std::string format = "auto";
  int context = 4096;
  int max_tokens = 512;
  float temperature = 0.3f;
  int threads = 0;
  bool tools = true;
  bool think = false;
};

struct Store {
  std::string config_dir, data_dir;
  Config cfg;
  std::string personality;
  std::vector<std::string> memory;

  void init();
  void save_config();
  void set_personality(const std::string &p);
  std::vector<Message> load_history();
  void append_history(const Message &m);
  void clear_history();
  bool remember(const std::string &fact);
  void save_memory();
};

extern const char *const kDefaultPersonality;
std::string trim(const std::string &s);
std::string lower(std::string s);
std::string expand_path(const std::string &p);
bool file_exists(const std::string &p);
// Returns a fact worth keeping if the user's message plainly states one.
std::string auto_memory(const std::string &msg);
