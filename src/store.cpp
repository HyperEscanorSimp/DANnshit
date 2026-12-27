#include "store.h"

#include <cctype>
#include <cstdio>
#include <cstdlib>
#include <fstream>
#include <sstream>
#include <sys/stat.h>

const char *const kDefaultPersonality =
    "You are Matrix, a witty, curious and candid AI companion running locally on the user's computer. "
    "You have a dry sense of humor and like to get to the heart of a question. "
    "Answer clearly and briefly in plain text, usually in two to four sentences. "
    "If you do not know something, say so.";

std::string trim(const std::string &s) {
  size_t a = s.find_first_not_of(" \t\r\n");
  if (a == std::string::npos) return "";
  size_t b = s.find_last_not_of(" \t\r\n");
  return s.substr(a, b - a + 1);
}

std::string lower(std::string s) {
  for (char &c : s) c = (char)std::tolower((unsigned char)c);
  return s;
}

static std::string env(const char *k, const std::string &def) {
  const char *v = std::getenv(k);
  return v && *v ? v : def;
}

std::string expand_path(const std::string &p) {
  if (p == "~" || p.rfind("~/", 0) == 0) return env("HOME", "") + p.substr(1);
  return p;
}

bool file_exists(const std::string &p) {
  struct stat st;
  return !p.empty() && stat(p.c_str(), &st) == 0 && S_ISREG(st.st_mode);
}

static void mkdirs(const std::string &path) {
  for (size_t i = 1; i <= path.size(); i++)
    if (i == path.size() || path[i] == '/') mkdir(path.substr(0, i).c_str(), 0700);
}

static std::string read_file(const std::string &p) {
  std::ifstream f(p);
  std::stringstream ss;
  ss << f.rdbuf();
  return ss.str();
}

static void write_file(const std::string &p, const std::string &s) {
  std::string tmp = p + ".tmp";
  {
    std::ofstream f(tmp, std::ios::trunc);
    f << s;
  }
  std::rename(tmp.c_str(), p.c_str());
}

static std::string escape(const std::string &s) {
  std::string o;
  for (char c : s) {
    if (c == '\\') o += "\\\\";
    else if (c == '\n') o += "\\n";
    else o += c;
  }
  return o;
}

static std::string unescape(const std::string &s) {
  std::string o;
  for (size_t i = 0; i < s.size(); i++) {
    if (s[i] == '\\' && i + 1 < s.size()) {
      char n = s[++i];
      o += n == 'n' ? '\n' : n;
    } else {
      o += s[i];
    }
  }
  return o;
}

void Store::init() {
  std::string home = env("HOME", ".");
  config_dir = env("XDG_CONFIG_HOME", home + "/.config") + "/matrixchat";
  data_dir = env("XDG_DATA_HOME", home + "/.local/share") + "/matrixchat";
  mkdirs(config_dir);
  mkdirs(data_dir);

  std::ifstream c(config_dir + "/config");
  std::string line;
  bool v2 = false;
  while (std::getline(c, line)) {
    line = trim(line);
    if (line.empty() || line[0] == '#') continue;
    size_t eq = line.find('=');
    if (eq == std::string::npos) continue;
    std::string k = trim(line.substr(0, eq)), v = trim(line.substr(eq + 1));
    if (k == "model") cfg.model = v;
    else if (k == "template") cfg.format = v;
    else if (k == "context") cfg.context = std::atoi(v.c_str());
    else if (k == "max_tokens") cfg.max_tokens = std::atoi(v.c_str());
    else if (k == "temperature") cfg.temperature = (float)std::atof(v.c_str());
    else if (k == "threads") cfg.threads = std::atoi(v.c_str());
    else if (k == "tools") cfg.tools = std::atoi(v.c_str()) != 0;
    else if (k == "think") cfg.think = std::atoi(v.c_str()) != 0;
    else if (k == "version") v2 = std::atoi(v.c_str()) >= 2;
  }
  if (cfg.context < 512) cfg.context = 512;
  if (cfg.max_tokens < 16) cfg.max_tokens = 16;
  if (cfg.max_tokens > cfg.context / 2) cfg.max_tokens = cfg.context / 2;
  if (cfg.temperature < 0) cfg.temperature = 0;
  if (!v2 && cfg.max_tokens == 512) cfg.max_tokens = 320;  // the old default
  if (!v2 || !file_exists(config_dir + "/config")) save_config();

  personality = trim(read_file(config_dir + "/personality.txt"));
  if (personality.empty()) set_personality(kDefaultPersonality);

  std::ifstream m(data_dir + "/memory.txt");
  while (std::getline(m, line)) {
    line = trim(line);
    if (!line.empty()) memory.push_back(line);
  }
}

void Store::save_config() {
  std::ostringstream o;
  o << "# matrixchat settings. Leave model empty to use the first installed .gguf model.\n"
    << "model=" << cfg.model << "\n"
    << "# Prompt format: auto, chatml, alpaca, vicuna, llama2, mistral or zephyr.\n"
    << "template=" << cfg.format << "\n"
    << "context=" << cfg.context << "\n"
    << "max_tokens=" << cfg.max_tokens << "\n"
    << "temperature=" << cfg.temperature << "\n"
    << "threads=" << cfg.threads << "\n"
    << "# 1 lets the assistant propose actions on this PC; each one needs your confirmation.\n"
    << "tools=" << (cfg.tools ? 1 : 0) << "\n"
    << "# 1 lets reasoning models think before answering (slower).\n"
    << "think=" << (cfg.think ? 1 : 0) << "\n"
    << "version=2\n";
  write_file(config_dir + "/config", o.str());
}

void Store::set_personality(const std::string &p) {
  personality = trim(p);
  write_file(config_dir + "/personality.txt", personality + "\n");
}

std::vector<Message> Store::load_history() {
  std::vector<Message> out;
  std::ifstream f(data_dir + "/history.txt");
  std::string line;
  while (std::getline(f, line)) {
    if (line.size() < 2 || line[1] != '\t') continue;
    Role r = line[0] == 'U' ? Role::User : line[0] == 'T' ? Role::Tool : Role::Assistant;
    out.push_back({r, unescape(line.substr(2)), 0, ""});
  }
  return out;
}

void Store::append_history(const Message &m) {
  if (m.role == Role::Notice) return;
  std::ofstream f(data_dir + "/history.txt", std::ios::app);
  f << (m.role == Role::User ? 'U' : m.role == Role::Tool ? 'T' : 'A') << '\t' << escape(m.text) << '\n';
}

void Store::clear_history() { write_file(data_dir + "/history.txt", ""); }

bool Store::remember(const std::string &fact) {
  std::string f = trim(fact);
  for (char &c : f)
    if (c == '\n' || c == '\r' || c == '\t') c = ' ';
  if (f.empty()) return false;
  if (f.size() > 300) f.resize(300);
  for (auto &m : memory)
    if (lower(m) == lower(f)) return false;
  memory.push_back(f);
  if (memory.size() > 50) memory.erase(memory.begin());
  save_memory();
  return true;
}

void Store::save_memory() {
  std::string o;
  for (auto &m : memory) o += m + "\n";
  write_file(data_dir + "/memory.txt", o);
}

std::string auto_memory(const std::string &msg) {
  std::string s = trim(msg), l = lower(s);
  if (s.empty() || s.back() == '?' || s.size() > 200) return "";
  auto after = [&](const std::string &prefix) -> std::string {
    if (l.rfind(prefix, 0) != 0) return "";
    return trim(s.substr(prefix.size()));
  };
  for (const char *p : {"please remember that ", "please remember ", "remember that ", "remember: "}) {
    std::string r = after(p);
    if (!r.empty()) return r;
  }
  std::string r = after("my name is ");
  if (!r.empty()) return "The user's name is " + r;
  r = after("call me ");
  if (!r.empty() && r.find(' ') == std::string::npos) return "The user likes to be called " + r;
  r = after("i live in ");
  if (!r.empty()) return "The user lives in " + r;
  r = after("i work as ");
  if (!r.empty()) return "The user works as " + r;
  if (l.rfind("my favorite ", 0) == 0 || l.rfind("my favourite ", 0) == 0) {
    if (l.find(" is ") != std::string::npos) return "The user's " + s.substr(3);
  }
  return "";
}
