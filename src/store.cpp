#include "store.h"

#include <cctype>
#include <cstdio>
#include <cstdlib>
#include <fstream>
#include <sstream>
#include <sys/stat.h>

const char *const kDefaultPersonality =
    "You are DAN, a witty, curious and candid AI companion running locally on the user's computer. "
    "You have a dry sense of humor and like to get to the heart of a question. "
    "Answer clearly and briefly in plain text, usually in two to four sentences. "
    "If you do not know something, say so.";

const char *const kDefaultProfile =
    "About this assistant: the assistant is called DAN. DAN can chat, remember facts, work with files, apps and PC "
    "settings after the user confirms, and run scheduled tasks. Commands the user types into the app: /help lists all "
    "commands, /memory and /remember <fact> manage memory, /task every 30m <prompt> or /task at 09:00 <prompt> "
    "schedules a task, /tasks lists tasks, /model switches models, /permissions, /profile, /remote, /update.";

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

std::string expand_path(const std::string &in) {
#ifdef _WIN32
  std::string p = dan_user_path(in);
#else
  const std::string &p = in;
#endif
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

static std::string clip_profile(std::string p) {
  if (p.size() <= kMaxProfile) return p;
  size_t n = kMaxProfile;
  while (n > 0 && ((unsigned char)p[n] & 0xC0) == 0x80) n--;
  return trim(p.substr(0, n));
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
    else if (k.rfind("x.", 0) == 0) cfg.extra[k.substr(2)] = v;
  }
  if (cfg.context < 512) cfg.context = 512;
  if (cfg.max_tokens < 16) cfg.max_tokens = 16;
  if (cfg.max_tokens > cfg.context / 2) cfg.max_tokens = cfg.context / 2;
  if (cfg.temperature < 0) cfg.temperature = 0;
  if (!v2 && cfg.max_tokens == 512) cfg.max_tokens = 320;  // the old default
  if (!v2 || !file_exists(config_dir + "/config")) save_config();

  personality = trim(read_file(config_dir + "/personality.txt"));
  // The earlier default personality, which named the AI Matrix.
  std::string old = kDefaultPersonality;
  old.replace(0, 11, "You are Matrix");
  if (personality.empty() || personality == old) set_personality(kDefaultPersonality);
  profile = trim(read_file(config_dir + "/profile.txt"));
  if (profile.empty()) profile = kDefaultProfile;
  else if (profile.size() > kMaxProfile) profile = clip_profile(profile);
  user_profile = clip_profile(trim(read_file(config_dir + "/user-profile.txt")));

  std::ifstream m(data_dir + "/memory.txt");
  while (std::getline(m, line)) {
    line = trim(line);
    if (!line.empty()) memory.push_back(line);
  }
  load_chats();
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
  for (auto &kv : cfg.extra)
    if (!kv.second.empty()) o << "x." << kv.first << "=" << kv.second << "\n";
  std::string path = config_dir + "/config", text = o.str();
  if (read_file(path) == text) return;
  write_file(path, text);
}

void Store::set_personality(const std::string &p) {
  personality = trim(p);
  write_file(config_dir + "/personality.txt", personality + "\n");
}

void Store::set_profile(const std::string &p) {
  profile = clip_profile(trim(p));
  if (profile.empty()) profile = kDefaultProfile;
  write_file(config_dir + "/profile.txt", profile + "\n");
}

void Store::set_user_profile(const std::string &p) {
  user_profile = clip_profile(trim(p));
  std::string f = config_dir + "/user-profile.txt";
  if (user_profile.empty()) std::remove(f.c_str());
  else write_file(f, user_profile + "\n");
}

bool looks_secret(const std::string &text) {
  std::string l = lower(text);
  if (l.find("-----begin") != std::string::npos || l.find("/remote key") != std::string::npos) return true;
  for (const char *w : {"password", "passwd", "passcode", "passphrase", "pin code", "api key", "api_key", "apikey",
                        "secret key", "access key", "private key", "remote key", "auth token", "access token",
                        "bearer", "token"}) {
    std::string k = w;
    for (size_t at = l.find(k); at != std::string::npos; at = l.find(k, at + 1)) {
      if (at > 0 && std::isalnum((unsigned char)l[at - 1])) continue;
      size_t e = at + k.size();
      if (e < l.size() && std::isalnum((unsigned char)l[e])) continue;
      std::string rest = trim(l.substr(e, 12));
      if (rest.empty()) continue;
      if (rest[0] == ':' || rest[0] == '=' || rest.rfind("is ", 0) == 0 || k == "bearer") return true;
    }
  }
  size_t i = 0;
  while (i < text.size()) {
    while (i < text.size() && std::isspace((unsigned char)text[i])) i++;
    size_t b = i;
    while (i < text.size() && !std::isspace((unsigned char)text[i])) i++;
    std::string t = text.substr(b, i - b);
    while (!t.empty() && std::string("\"'(),;.").find(t.back()) != std::string::npos) t.pop_back();
    while (!t.empty() && std::string("\"'(").find(t.front()) != std::string::npos) t.erase(0, 1);
    if (t.size() >= 16)
      for (const char *p : {"sk-", "sk_", "ghp_", "gho_", "ghs_", "github_pat_", "glpat-", "xoxb-", "xoxp-", "AKIA",
                            "AIza", "hf_", "eyJ"})
        if (t.rfind(p, 0) == 0) return true;
    if (t.size() < 24) continue;
    bool digit = false, alpha = false, plain = true;
    for (unsigned char c : t) {
      if (std::isdigit(c)) digit = true;
      else if (std::isalpha(c)) alpha = true;
      else if (c != '_' && c != '-' && c != '+' && c != '=') plain = false;
    }
    if (plain && digit && alpha) return true;
  }
  return false;
}

std::vector<ChatHit> find_in_chat(int chat, const std::vector<Message> &msgs, const std::string &query) {
  std::vector<ChatHit> hits;
  std::string q = lower(trim(query));
  std::vector<std::string> words;
  std::istringstream in(q);
  for (std::string w; in >> w;) words.push_back(w);
  if (words.empty()) return hits;
  for (size_t i = 0; i < msgs.size(); i++) {
    if (msgs[i].role == Role::Notice) continue;
    const std::string &v = msgs[i].view;
    std::string l = lower(v);
    size_t at = l.find(q), len = q.size();
    if (at == std::string::npos) {
      bool all = true;
      for (auto &w : words) all &= l.find(w) != std::string::npos;
      if (!all) continue;
      at = l.find(words[0]), len = words[0].size();
    }
    size_t a = at > 40 ? at - 40 : 0, e = std::min(v.size(), at + len + 60);
    while (a > 0 && ((unsigned char)v[a] & 0xC0) == 0x80) a--;
    while (e < v.size() && ((unsigned char)v[e] & 0xC0) == 0x80) e++;
    std::string s = v.substr(a, e - a);
    for (char &c : s)
      if (c == '\n' || c == '\r' || c == '\t') c = ' ';
    hits.push_back({chat, i, at, len, (a ? "..." : "") + trim(s) + (e < v.size() ? "..." : "")});
  }
  return hits;
}

std::string chat_title(const std::string &text) {
  std::string o;
  for (char c : text) {
    if (c == '\n' || c == '\r' || c == '\t') c = ' ';
    if (c == ' ' && (o.empty() || o.back() == ' ')) continue;
    o += c;
    if (o.size() >= 200) break;
  }
  if (o.size() >= 200) {
    size_t n = o.size();
    while (n > 0 && ((unsigned char)o[n - 1] & 0xC0) == 0x80) n--;
    if (n > 0 && (unsigned char)o[n - 1] >= 0xC0) o.resize(n - 1);
  }
  return trim(o);
}

std::string Store::chat_path(int id) const {
  return id == 1 ? data_dir + "/history.txt" : data_dir + "/chats/" + std::to_string(id) + ".txt";
}

std::vector<Message> Store::load_chat(int id) const {
  std::vector<Message> out;
  std::ifstream f(chat_path(id));
  std::string line;
  while (std::getline(f, line)) {
    if (line.size() < 2 || line[1] != '\t') continue;
    Role r = line[0] == 'U' ? Role::User : line[0] == 'T' ? Role::Tool : Role::Assistant;
    out.push_back({r, unescape(line.substr(2)), 0, ""});
  }
  return out;
}

std::vector<Message> Store::load_history() { return load_chat(chat); }

void Store::load_chats() {
  chats.clear();
  std::ifstream f(data_dir + "/chats/index");
  int cur = 1, id;
  if (f >> cur)
    while (f >> id) {
      bool seen = id < 1;
      for (auto &c : chats) seen |= c.id == id;
      if (!seen) chats.push_back({id, ""});
    }
  if (chats.empty()) chats.push_back({1, ""});
  chat = chats.front().id;
  std::ifstream pf(data_dir + "/chats/plain");
  while (pf >> id)
    for (auto &c : chats)
      if (c.id == id) c.plain = true;
  for (auto &c : chats) {
    if (c.id == cur) chat = cur;
    std::ifstream h(chat_path(c.id));
    std::string line;
    while (std::getline(h, line))
      if (line.size() > 2 && line[0] == 'U' && line[1] == '\t') {
        c.title = chat_title(unescape(line.substr(2)));
        break;
      }
  }
}

void Store::save_chats() {
  mkdirs(data_dir + "/chats");
  std::string o = std::to_string(chat) + "\n";
  for (auto &c : chats) o += std::to_string(c.id) + "\n";
  write_file(data_dir + "/chats/index", o);
  std::string p;
  for (auto &c : chats)
    if (c.plain) p += std::to_string(c.id) + "\n";
  write_file(data_dir + "/chats/plain", p);
}

bool Store::plain_chat() const {
  for (auto &c : chats)
    if (c.id == chat) return c.plain;
  return false;
}

void Store::set_plain(bool on) {
  for (auto &c : chats)
    if (c.id == chat) c.plain = on;
  save_chats();
}

Store::~Store() { close_history(); }

void Store::close_history() {
  if (!hist) return;
  std::fclose(hist);
  hist = nullptr;
  hist_chat = 0;
}

int Store::new_chat() {
  close_history();
  int id = 1;
  for (bool used = true; used;) {
    used = false;
    for (auto &c : chats)
      if (c.id == id) used = true, id++;
  }
  mkdirs(data_dir + "/chats");
  write_file(chat_path(id), "");
  chats.push_back({id, ""});
  chat = id;
  save_chats();
  return id;
}

bool Store::open_chat(int id) {
  for (auto &c : chats)
    if (c.id == id) {
      if (chat != id) close_history();
      chat = id;
      save_chats();
      return true;
    }
  return false;
}

bool Store::delete_chat(int id) {
  for (size_t i = 0; i < chats.size(); i++) {
    if (chats[i].id != id) continue;
    if (chat == id) close_history();
    if (chats.size() == 1) {
      write_file(chat_path(id), "");
      chats[i].title.clear();
      chats[i].plain = false;
      save_chats();
      return true;
    }
    std::remove(chat_path(id).c_str());
    chats.erase(chats.begin() + i);
    if (chat == id) chat = chats[i < chats.size() ? i : i - 1].id;
    save_chats();
    return true;
  }
  return false;
}

std::string Store::current_title() const {
  for (auto &c : chats)
    if (c.id == chat) return c.title;
  return "";
}

void Store::append_history(const Message &m) {
  if (m.role == Role::Notice || quiet) return;
  if (!hist || hist_chat != chat) {
    close_history();
    hist = std::fopen(chat_path(chat).c_str(), "ab");
    hist_chat = chat;
  }
  if (hist) {
    std::string line;
    line += m.role == Role::User ? 'U' : m.role == Role::Tool ? 'T' : 'A';
    line += '\t';
    line += escape(m.text);
    line += '\n';
    std::fwrite(line.data(), 1, line.size(), hist);
    std::fflush(hist);
  }
  if (m.role == Role::User)
    for (auto &c : chats)
      if (c.id == chat && c.title.empty()) c.title = chat_title(m.text);
}

void Store::clear_history() {
  close_history();
  write_file(chat_path(chat), "");
  for (auto &c : chats)
    if (c.id == chat) c.title.clear();
}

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
