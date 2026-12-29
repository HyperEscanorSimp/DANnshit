#include "tools.h"
#include "store.h"

#include <algorithm>
#include <cctype>
#include <cerrno>
#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <fcntl.h>
#include <filesystem>
#include <fstream>
#include <poll.h>
#include <signal.h>
#include <sys/prctl.h>
#include <sys/stat.h>
#include <sys/wait.h>
#include <unistd.h>

namespace fs = std::filesystem;
using std::string;
using std::vector;

namespace {

const size_t kMaxSummary = 700, kMaxWrite = 64000, kMaxOutput = 2000, kMaxRead = 4000, kMaxEdit = 1 << 20;
const int kTimeoutMs = 20000;

struct Tool {
  const char *name, *desc;
  const char *p1, *d1, *p2, *d2;
  const char *p3 = nullptr, *d3 = nullptr;
  const char *p4 = nullptr, *d4 = nullptr;
};

// Self-explanatory parameters have no description, which keeps the prompt short.
const Tool kTools[] = {
    {"open_app", "Launch an application on the user's computer.", "app", nullptr, nullptr, nullptr},
    {"open_file", "Open a file in its default application.", "path",
     "Relative to the home folder, or absolute.", nullptr, nullptr},
    {"list_files", "List the files and folders inside a directory.", "path", nullptr, nullptr, nullptr},
    {"read_file", "Read the text contents of a file.", "path", nullptr, nullptr, nullptr},
    {"write_file", "Write text content to a file, creating or overwriting it.", "path", nullptr, "content",
     "Text to write."},
    {"append_file", "Add text to the end of a file, creating the file if needed.", "path", nullptr, "content",
     "Text to add."},
    {"edit_file", "Replace one exact passage of text inside an existing file.", "path", nullptr, "old_text",
     "The exact text to replace. It must appear once in the file.", "new_text", "Replacement text."},
    {"create_folder", "Create a new folder.", "path", nullptr, nullptr, nullptr},
    {"copy_file", "Copy a file to a new location.", "source", "File to copy.", "destination", "Destination path."},
    {"move_file", "Move or rename a file.", "source", "Current path.", "destination", "New path."},
    {"delete_file", "Delete a file.", "path", nullptr, nullptr, nullptr},
#ifdef _WIN32
    {"run_command", "Run a Windows Command Prompt (cmd.exe) command on the user's computer and return its output.", "command",
#else
    {"run_command", "Run a shell command on the user's computer and return its output.", "command",
#endif
     nullptr, nullptr, nullptr},
    {"set_volume", "Change the system audio volume.", "level",
     "A number from 0 to 100, or one of: up, down, mute, unmute.", nullptr, nullptr},
    {"set_brightness", "Set the screen brightness.", "level", "Brightness level from 0 to 100.", nullptr, nullptr},
};

const Tool kTaskTool = {"edit_task", "Change the prompt or schedule of one of the user's existing tasks.",
                        "task", "The number of the task to change.", "prompt",
                        "The complete new prompt for the task. Leave out to keep the current prompt.", "schedule",
                        "The new schedule, such as every 30m, every 2h or at 09:00. Leave out to keep the current schedule."};

const Tool kModelTool = {"switch_model", "Switch the app to another installed model.", "model",
                         "The file name of the installed model to switch to.", nullptr, nullptr};

const Tool kClickTool = {"click_screen", "Find something on the user's screen and click it with the mouse.", "target",
                         "What to click, such as the Save button.", "button",
                         "left, right or double. Leave out for a left click."};
const Tool kVisionSwitchTool = {"switch_vision_model", "Switch the vision model used to look at the screen.", "model",
                                "The file name of the installed vision model to switch to.", nullptr, nullptr};
const Tool kVisionTypeTool = {"add_vision_type", "Add a new type of vision model that describes how to ask it for a point on screen.",
                              "name", "A short name for the type.", "match",
                              "Text found in the file names of models of this type.", "prompt",
                              "The prompt sent with the screenshot. Use {target} where the thing to find goes.",
                              "coordinates", "How the model gives coordinates: 1000 for 0-1000, 1 for 0-1, or pixels."};

const Tool kGetModelTool = {"download_model", "Download a model from a Hugging Face repository and switch to it. The app picks the file that best fits this computer.",
                            "repo", "The Hugging Face repository as owner/name.", nullptr, nullptr};

const Tool kSplitTool = {"split_work", "Split the user's request into independent subtasks that run separately, here or on other DAN instances.",
                         "subtasks", "Two to six self-contained subtasks, one per line.", nullptr, nullptr};

const Tool kPageTool = {"use_page", "Use an element on the web page open in Brave.", "action",
                        "One of: click, type, select, enter, scroll, back, forward, reload.", "element",
                        "The number of the element from the page listing. Leave out for scroll, back, forward and reload.", "text",
                        "The text to type, the option to select, or up, down, top or bottom for scroll."};

string q(const string &s) { return "\"" + s + "\""; }

string schema(const Tool &t) {
  auto prop = [](const char *n, const char *d) {
    return q(n) + ": {\"type\": \"string\"" + (d ? ", \"description\": " + q(d) : "") + "}";
  };
  string props = prop(t.p1, t.d1), req = q(t.p1);
  bool optional = &t == &kTaskTool || &t == &kClickTool || &t == &kVisionTypeTool || &t == &kPageTool;
  if (t.p2) props += ", " + prop(t.p2, t.d2);
  if (t.p3) props += ", " + prop(t.p3, t.d3);
  if (t.p4) props += ", " + prop(t.p4, t.d4);
  if (t.p2 && !optional) req += ", " + q(t.p2);
  if (t.p3 && !optional) req += ", " + q(t.p3);
  return "{\"name\": " + q(t.name) + ", \"description\": " + q(t.desc) +
         ", \"parameters\": {\"type\": \"object\", \"properties\": {" + props + "}, \"required\": [" + req + "]}}";
}

string join(const vector<string> &v, const string &sep) {
  string o;
  for (size_t i = 0; i < v.size(); i++) o += (i ? sep : "") + v[i];
  return o;
}

// ---------- parsing ----------

bool at(const string &s, size_t i, const char *tag) { return s.compare(i, strlen(tag), tag) == 0; }

// Returns the offset of the next tool-call tag outside <think> blocks, appending visible text to `vis`.
size_t scan(const string &s, string *vis) {
  size_t i = 0;
  size_t close = s.find("</think>"), open = s.find("<think>");
  if (close != string::npos && open > close) {
    // Some models omit the opening <think>.
    size_t first = std::min({s.find("<tool_call>"), s.find("<function="), s.find("<|tool_call_start|>")});
    if (close < first) i = close + 8;
  }
  while (i < s.size()) {
    size_t lt = s.find('<', i);
    if (vis) vis->append(s, i, (lt == string::npos ? s.size() : lt) - i);
    if (lt == string::npos) break;
    i = lt;
    if (at(s, i, "<think>")) {
      size_t e = s.find("</think>", i + 7);
      if (e == string::npos) break;
      i = e + 8;
    } else if (at(s, i, "<tool_call>") || at(s, i, "<function=") || at(s, i, "<|tool_call_start|>")) {
      return i;
    } else {
      if (vis) *vis += '<';
      i++;
    }
  }
  return string::npos;
}

void utf8(string &o, unsigned c) {
  if (c < 0x80) o += (char)c;
  else if (c < 0x800) o += (char)(0xC0 | c >> 6), o += (char)(0x80 | (c & 0x3F));
  else if (c < 0x10000) o += (char)(0xE0 | c >> 12), o += (char)(0x80 | (c >> 6 & 0x3F)), o += (char)(0x80 | (c & 0x3F));
  else
    o += (char)(0xF0 | c >> 18), o += (char)(0x80 | (c >> 12 & 0x3F)), o += (char)(0x80 | (c >> 6 & 0x3F)),
        o += (char)(0x80 | (c & 0x3F));
}

struct Cur {
  const string &s;
  size_t i;
  bool ok = true;

  char peek() {
    while (i < s.size() && isspace((unsigned char)s[i])) i++;
    return i < s.size() ? s[i] : 0;
  }
  bool eat(char c) {
    if (peek() != c) return false;
    i++;
    return true;
  }
  void need(char c) {
    if (!eat(c)) ok = false;
  }
  unsigned hex4() {
    unsigned v = 0;
    for (int k = 0; k < 4; k++) {
      if (i >= s.size() || !isxdigit((unsigned char)s[i])) return ok = false, 0;
      char c = s[i++];
      v = v * 16 + (isdigit((unsigned char)c) ? c - '0' : (tolower((unsigned char)c) - 'a' + 10));
    }
    return v;
  }
  string str() {
    char quote = peek();
    if (quote != '"' && quote != '\'') return ok = false, "";
    i++;
    string o;
    while (i < s.size()) {
      char c = s[i++];
      if (c == quote) return o;
      if (c != '\\') {
        o += c;
        continue;
      }
      if (i >= s.size()) break;
      c = s[i++];
      switch (c) {
        case 'n': o += '\n'; break;
        case 't': o += '\t'; break;
        case 'r': o += '\r'; break;
        case 'b': o += '\b'; break;
        case 'f': o += '\f'; break;
        case 'u': {
          unsigned u = hex4();
          if (u >= 0xD800 && u < 0xDC00 && at(s, i, "\\u")) {
            i += 2;
            unsigned lo = hex4();
            if (lo >= 0xDC00 && lo < 0xE000) u = 0x10000 + ((u - 0xD800) << 10) + (lo - 0xDC00);
          }
          utf8(o, u);
          break;
        }
        case 'x':
          if (i + 1 < s.size() && isxdigit((unsigned char)s[i]) && isxdigit((unsigned char)s[i + 1])) {
            o += (char)strtol(s.substr(i, 2).c_str(), nullptr, 16);
            i += 2;
            break;
          }
          o += c;
          break;
        default: o += c;
      }
    }
    return ok = false, "";
  }
  string ident() {
    peek();
    size_t b = i;
    while (i < s.size() && (isalnum((unsigned char)s[i]) || s[i] == '_' || s[i] == '-' || s[i] == '.')) i++;
    if (i == b) ok = false;
    return s.substr(b, i - b);
  }
  // Parses a JSON/Python value into a string; containers are kept verbatim.
  string value(int depth = 0) {
    char c = peek();
    if (c == '"' || c == '\'') return str();
    size_t b = i;
    if (c == '{' || c == '[') {
      if (depth > 16) return ok = false, "";
      char end = c == '{' ? '}' : ']';
      i++;
      if (!eat(end)) {
        do {
          if (c == '{') str(), need(':');
          value(depth + 1);
        } while (ok && eat(','));
        need(end);
      }
      return s.substr(b, i - b);
    }
    while (i < s.size() && (isalnum((unsigned char)s[i]) || strchr("+-._", s[i]))) i++;
    if (i == b) ok = false;
    return s.substr(b, i - b);
  }
  void object(std::map<string, string> &m) {
    need('{');
    if (eat('}')) return;
    do {
      string k = str();
      need(':');
      m[k] = value();
    } while (ok && eat(','));
    need('}');
  }
};

bool parse_json(const string &s, size_t i, ToolCall &t) {
  Cur c{s, i};
  c.need('{');
  if (c.eat('}')) return false;
  do {
    string k = c.str();
    c.need(':');
    if (k == "name") {
      t.name = c.str();
    } else if (k == "arguments" || k == "parameters") {
      if (c.peek() == '"') {
        string inner = c.str();
        Cur d{inner, 0};
        d.object(t.args);
        if (!d.ok) c.ok = false;
      } else {
        c.object(t.args);
      }
    } else {
      c.value();
    }
  } while (c.ok && c.eat(','));
  c.need('}');
  return c.ok && !t.name.empty();
}

bool parse_xml(const string &s, size_t i, ToolCall &t) {
  i += 10;  // <function=
  size_t gt = s.find('>', i);
  if (gt == string::npos) return false;
  t.name = trim(s.substr(i, gt - i));
  i = gt + 1;
  for (;;) {
    while (i < s.size() && isspace((unsigned char)s[i])) i++;
    if (at(s, i, "</function>")) return !t.name.empty();
    if (!at(s, i, "<parameter=")) return false;
    i += 11;
    gt = s.find('>', i);
    if (gt == string::npos) return false;
    string k = trim(s.substr(i, gt - i));
    size_t e = s.find("</parameter>", gt + 1);
    if (e == string::npos) return false;
    string v = s.substr(gt + 1, e - gt - 1);
    if (v.rfind("\r\n", 0) == 0) v.erase(0, 2);
    else if (!v.empty() && v[0] == '\n') v.erase(0, 1);
    if (!v.empty() && v.back() == '\n') {
      v.pop_back();
      if (!v.empty() && v.back() == '\r') v.pop_back();
    }
    t.args[k] = v;
    i = e + 12;
  }
}

bool parse_python(const string &s, size_t i, ToolCall &t) {
  Cur c{s, i + 19};  // <|tool_call_start|>
  c.eat('[');
  t.name = c.ident();
  c.need('(');
  if (!c.eat(')')) {
    do {
      if (c.peek() == ')') break;
      string k = c.ident();
      c.need('=');
      t.args[k] = c.value();
    } while (c.ok && c.eat(','));
    c.need(')');
  }
  return c.ok && !t.name.empty();
}

// ---------- planning ----------

string home() {
  const char *h = getenv("HOME");
  if (!h || h[0] != '/') return "";
  string r = fs::path(h).lexically_normal().string();
  if (r.size() > 1 && r.back() == '/') r.pop_back();
  return r;
}

string resolve(const string &p) {
  string e = expand_path(trim(p));
  fs::path path = e[0] == '/' ? fs::path(e) : fs::path(home()) / e;
  string r = path.lexically_normal().string();
  if (r.size() > 1 && r.back() == '/') r.pop_back();
  return r;
}

bool exists(const string &p) {
  struct stat st;
  return lstat(p.c_str(), &st) == 0;
}
bool is_dir(const string &p) {
  std::error_code ec;
  return fs::is_directory(p, ec);
}
bool is_file(const string &p) {
  std::error_code ec;
  return fs::is_regular_file(p, ec);
}

#ifdef _WIN32
bool executable(const string &p) { return access(p.c_str(), X_OK) == 0; }
#else
bool executable(const string &p) { return is_file(p) && access(p.c_str(), X_OK) == 0; }
#endif

string which(const string &name) {
  if (name.empty()) return "";
#ifdef _WIN32
  if (name.find('\\') != string::npos) {
    string p = resolve(name);
    return executable(p) ? p : "";
  }
#endif
  if (name.find('/') != string::npos) {
    string p = resolve(name);
    return executable(p) ? p : "";
  }
  const char *env = getenv("PATH");
  string path = env ? env : "/usr/bin:/bin";
  for (size_t b = 0; b <= path.size();) {
    size_t e = path.find(':', b);
    if (e == string::npos) e = path.size();
    string dir = path.substr(b, e - b);
    if (!dir.empty() && dir[0] == '/' && executable(dir + "/" + name)) return resolve(dir + "/" + name);
    b = e + 1;
  }
  return "";
}

bool escalates(const string &cmd) {
  string s;
  for (char c : lower(cmd))
    if (c != '\'' && c != '"' && c != '\\') s += c;
  for (size_t i = 0; i < s.size();) {
    if (!isalnum((unsigned char)s[i]) && s[i] != '_') {
      i++;
      continue;
    }
    size_t b = i;
    while (i < s.size() && (isalnum((unsigned char)s[i]) || s[i] == '_')) i++;
    string w = s.substr(b, i - b);
#ifdef _WIN32
    for (const char *bad : {"sudo", "su", "doas", "pkexec", "run0", "gksu", "kdesu", "runas", "gsudo"})
#else
    for (const char *bad : {"sudo", "su", "doas", "pkexec", "run0", "gksu", "kdesu"})
#endif
      if (w == bad) return true;
  }
  return false;
}

string cmdline(const vector<string> &argv) {
  vector<string> parts;
  for (auto &a : argv) {
    bool plain = !a.empty() && a.find_first_not_of("abcdefghijklmnopqrstuvwxyzABCDEFGHIJKLMNOPQRSTUVWXYZ0123456789-_./:=@%+,") == string::npos;
    if (plain) {
      parts.push_back(a);
      continue;
    }
    string o = "'";
    for (char c : a) o += c == '\'' ? string("'\\''") : string(1, c);
    parts.push_back(o + "'");
  }
  return join(parts, " ");
}

vector<string> parse_exec(const string &raw) {
  string s;
  for (size_t i = 0; i < raw.size(); i++) {
    if (raw[i] == '\\' && i + 1 < raw.size()) {
      char n = raw[++i];
      s += n == 's' ? ' ' : n == 'n' ? '\n' : n == 't' ? '\t' : n == 'r' ? '\r' : n;
    } else {
      s += raw[i];
    }
  }
  vector<string> out;
  string cur;
  bool have = false;
  char quote = 0;
  auto flush = [&] {
    if (have) out.push_back(cur);
    cur.clear(), have = false;
  };
  for (size_t i = 0; i < s.size(); i++) {
    char c = s[i];
    if (quote) {
      if (c == quote) quote = 0;
      else if (c == '\\' && quote == '"' && i + 1 < s.size()) cur += s[++i];
      else if (c == '%' && i + 1 < s.size()) {
        if (s[++i] == '%') cur += '%';
      } else cur += c;
    } else if (isspace((unsigned char)c)) {
      flush();
    } else if (c == '"' || c == '\'') {
      quote = c, have = true;
    } else if (c == '%' && i + 1 < s.size()) {
      if (s[++i] == '%') cur += '%', have = true;
    } else if (c == '\\' && i + 1 < s.size()) {
      cur += s[++i], have = true;
    } else {
      cur += c, have = true;
    }
  }
  flush();
  // Drop Flatpak's now-empty file-forwarding markers.
  for (size_t i = 0; i + 1 < out.size(); i++)
    if ((out[i] == "@@" || out[i] == "@@u") && out[i + 1] == "@@") out.erase(out.begin() + i, out.begin() + i + 2), i--;
  out.erase(std::remove(out.begin(), out.end(), "--file-forwarding"), out.end());
  return out;
}

bool find_app(const string &want, string &label, vector<string> &argv) {
#ifdef _WIN32
  return dan_find_app(want, label, argv);
#endif
  string w = lower(want);
  if (w.size() > 8 && w.compare(w.size() - 8, 8, ".desktop") == 0) w.resize(w.size() - 8);
  string h = home();
  int best = 3;
  size_t best_len = 0;
  for (const string &dir : {h + "/.local/share/applications", string("/usr/share/applications"),
                            string("/var/lib/flatpak/exports/share/applications"),
                            h + "/.local/share/flatpak/exports/share/applications"}) {
    std::error_code ec;
    vector<fs::path> files;
    for (auto &e : fs::directory_iterator(dir, ec))
      if (e.path().extension() == ".desktop") files.push_back(e.path());
    std::sort(files.begin(), files.end());
    for (auto &f : files) {
      std::ifstream in(f);
      string line, name, exec, type = "Application";
      bool entry = false, hidden = false;
      while (std::getline(in, line)) {
        line = trim(line);
        if (!line.empty() && line[0] == '[') {
          entry = line == "[Desktop Entry]";
          continue;
        }
        size_t eq = line.find('=');
        if (!entry || eq == string::npos) continue;
        string k = trim(line.substr(0, eq)), v = trim(line.substr(eq + 1));
        if (k == "Name") name = v;
        else if (k == "Exec") exec = v;
        else if (k == "Type") type = v;
        else if ((k == "Hidden" || k == "NoDisplay") && v == "true") hidden = true;
      }
      if (hidden || exec.empty() || type != "Application") continue;
      int rank = 3;
      for (const string &cand : {lower(name), lower(f.stem().string())}) {
        if (cand.empty()) continue;
        size_t pos = cand.find(w);
        if (cand == w) rank = 0;
        else if (pos == 0) rank = std::min(rank, 1);
        else if (pos != string::npos) rank = std::min(rank, 2);
      }
      size_t len = name.empty() ? f.stem().string().size() : name.size();
      if (rank == 3 || rank > best || (rank == best && (rank == 0 || len >= best_len))) continue;
      vector<string> args = parse_exec(exec);
      if (args.empty()) continue;
      string bin = which(args[0]);
      if (bin.empty()) continue;
      args[0] = bin;
      best = rank, best_len = len, argv = args, label = name.empty() ? f.stem().string() : name;
    }
  }
  return best < 3;
}

int percent(string v) {
  v = trim(v);
  if (!v.empty() && v.back() == '%') v.pop_back();
  if (v.empty() || v.size() > 3 || v.find_first_not_of("0123456789") != string::npos) return -1;
  int n = atoi(v.c_str());
  return n <= 100 ? n : -1;
}

// Finds a connected display from sysfs so planning never runs a program.
string connected_output() {
  string found;
  std::error_code ec;
  for (auto &e : fs::directory_iterator("/sys/class/drm", ec)) {
    string n = e.path().filename().string();
    size_t dash = n.find('-');
    if (n.rfind("card", 0) != 0 || dash == string::npos) continue;
    std::ifstream st(e.path() / "status");
    string status;
    st >> status;
    if (status != "connected") continue;
    string out = n.substr(dash + 1);
    if (out.rfind("HDMI-A-", 0) == 0 || out.rfind("HDMI-B-", 0) == 0) out = "HDMI-" + out.substr(7);
    if (out.rfind("eDP", 0) == 0 || out.rfind("LVDS", 0) == 0 || out.rfind("DSI", 0) == 0) return out;
    if (found.empty() || out < found) found = out;
  }
  return found;
}

bool protected_path(const string &p) {
  if (p == "/" || p == home()) return true;
  std::error_code ec;
  return !fs::is_symlink(p, ec) && fs::equivalent(p, home(), ec);
}

bool nonempty_dir(const string &p) {
  std::error_code ec;
  return !fs::is_symlink(p, ec) && is_dir(p) && !fs::is_empty(p, ec);
}

bool binary(const string &s, bool truncated) {
  for (size_t i = 0; i < s.size();) {
    unsigned char c = s[i];
    if (c < 0x80) {
      if (c == 0 || (c < 0x20 && !strchr("\t\n\r\f\v\x1b", c))) return true;
      i++;
      continue;
    }
    int n = c >= 0xF0 && c < 0xF5 ? 3 : c >= 0xE0 && c < 0xF0 ? 2 : c >= 0xC2 && c < 0xE0 ? 1 : -1;
    if (n < 0) return true;
    for (int k = 1; k <= n; k++) {
      if (i + k >= s.size()) return !truncated;
      if (((unsigned char)s[i + k] & 0xC0) != 0x80) return true;
    }
    i += n + 1;
  }
  return false;
}

// Reads a whole text file for editing. Returns "" or an error.
string load_text(const string &p, string &out) {
  int fd = open(p.c_str(), O_RDONLY | O_NONBLOCK | O_CLOEXEC);
  if (fd < 0) return p + ": " + strerror(errno);
  struct stat st;
  if (fstat(fd, &st) != 0 || !S_ISREG(st.st_mode)) {
    close(fd);
    return "Not a regular file: " + p;
  }
  if ((size_t)st.st_size > kMaxEdit) {
    close(fd);
    return p + " is too large to edit";
  }
  out.assign((size_t)st.st_size, '\0');
  size_t got = 0;
  while (got < out.size()) {
    ssize_t n = read(fd, &out[got], out.size() - got);
    if (n < 0 && errno == EINTR) continue;
    if (n <= 0) break;
    got += n;
  }
  close(fd);
  if (got != out.size()) return "Could not read " + p;
  if (binary(out, false)) return p + " looks like a binary file";
  return "";
}

}  // namespace

string write_summary(const string &path, const string &content, bool overwrite, bool make_dirs) {
  return (overwrite ? "Overwrite the existing file " : "Create the new file ") + path +
         (make_dirs ? " (and its missing folders)" : "") + " with:\n" + content;
}

bool writes_file(const string &t) { return t == "write_file" || t == "append_file" || t == "edit_file"; }

string file_write_summary(const Action &act, const string &path) {
  string dir = fs::path(path).parent_path().string();
  bool make = !is_dir(dir);
  if (act.tool == "append_file")
    return "Append to " + path + (make ? " (creating its missing folders)" : "") + ":\n" + act.b;
  if (act.tool == "edit_file") return "Edit " + path + " by replacing:\n" + act.b + "\nwith:\n" + act.c;
  return write_summary(path, act.b, act.summary.rfind("Overwrite", 0) == 0, make);
}

static vector<string> tool_list(int chat_tools, bool extra_only = false) {
  vector<string> v;
  auto add = [&](const Tool &t) {
    v.push_back(extra_only ? schema(t) : "{\"type\": \"function\", \"function\": " + schema(t) + "}");
  };
  if (!extra_only)
    for (auto &t : kTools) add(t);
  if (chat_tools & kTaskToolOn) add(kTaskTool);
  if (chat_tools & kModelToolOn) add(kModelTool);
  if (chat_tools & kClickToolOn) add(kClickTool);
  if (chat_tools & kVisionToolOn) add(kVisionSwitchTool), add(kVisionTypeTool);
  if (chat_tools & kGetModelToolOn) add(kGetModelTool);
  if (chat_tools & kSplitToolOn) add(kSplitTool);
  if (chat_tools & kPageToolOn) add(kPageTool);
  return v;
}

string tools_json(int chat_tools) { return "[" + join(tool_list(chat_tools), ", ") + "]"; }

string extra_tools_lines(int chat_tools) { return join(tool_list(chat_tools, true), "\n"); }

string with_tools(const string &system, int chat_tools) {
  vector<string> wrapped = tool_list(chat_tools);
  return system +
         "\n\n# Tools\n\nYou may call one or more functions to assist with the user query.\n\n"
         "You are provided with function signatures within <tools></tools> XML tags:\n<tools>\n" +
         join(wrapped, "\n") +
         "\n</tools>\n\nFor each function call, return a json object with function name and arguments within "
         "<tool_call></tool_call> XML tags:\n<tool_call>\n{\"name\": <function-name>, \"arguments\": "
         "<args-json-object>}\n</tool_call>";
}

bool parse_tool_call(const string &raw, ToolCall &out) {
  size_t i = scan(raw, nullptr);
  if (i == string::npos) {
    // Llama 3.x replies with a bare JSON object.
    size_t b = raw.find_first_not_of(" \t\r\n");
    size_t th = raw.find("</think>");
    if (th != string::npos) b = raw.find_first_not_of(" \t\r\n", th + 8);
    ToolCall t;
    if (b == string::npos || raw[b] != '{' || !parse_json(raw, b, t)) return false;
    if (chat_only(t.name)) return out = std::move(t), true;
    for (auto &k : kTools)
      if (t.name == k.name) return out = std::move(t), true;
    return false;
  }
  ToolCall t;
  bool ok;
  if (at(raw, i, "<|tool_call_start|>")) {
    ok = parse_python(raw, i, t);
  } else if (at(raw, i, "<function=")) {
    ok = parse_xml(raw, i, t);
  } else {
    i += 11;
    while (i < raw.size() && isspace((unsigned char)raw[i])) i++;
    if (at(raw, i, "```")) {
      size_t nl = raw.find('\n', i);
      if (nl != string::npos) i = nl + 1;
      while (i < raw.size() && isspace((unsigned char)raw[i])) i++;
    }
    ok = at(raw, i, "<function=") ? parse_xml(raw, i, t) : parse_json(raw, i, t);
  }
  if (ok) {
    if (t.name.size() > 1 && t.name[0] == '_' && chat_only(t.name.substr(1))) t.name.erase(0, 1);
    std::vector<std::pair<size_t, string>> at_;
    for (auto &kv : t.args) {
      size_t k = raw.find("<parameter=" + kv.first + ">", i);
      if (k == string::npos) k = raw.find(kv.first, i);
      at_.push_back({k, kv.first});
    }
    std::sort(at_.begin(), at_.end());
    for (auto &kv : at_) t.order.push_back(kv.second);
    out = std::move(t);
  }
  return ok;
}

bool cut_off_tool_call(const string &raw) {
  ToolCall t;
  return scan(raw, nullptr) != string::npos && !parse_tool_call(raw, t);
}

string cut_turn_marker(const string &text) {
  size_t from = text.find_first_not_of(" \r\n");
  if (from == string::npos) return text;
  if (text.compare(from, 8, "<|im_end") == 0) {
    from = text.find('>', from);
    if (from == string::npos) return "";
    from++;
  } else {
    from = 0;
  }
  size_t cut = std::min(text.find("<|im_end", from), text.find("<|im_start", from));
  if (!from && cut == string::npos) return text;
  return trim(text.substr(from, cut == string::npos ? cut : cut - from));
}

string visible_text(const string &full, bool streaming) {
  string v, raw = cut_turn_marker(full);
  bool cut = scan(raw, &v) != string::npos;
  if (!cut && !streaming) {
    ToolCall t;
    if (parse_tool_call(raw, t)) return "";
  }
  if (streaming && !cut) {
    size_t lt = v.rfind('<');
    if (lt != string::npos) {
      string tail = v.substr(lt);
      for (const char *tag : {"<think>", "<tool_call>", "<function=", "<|tool_call_start|>"})
        if (tail.size() < strlen(tag) && strncmp(tag, tail.c_str(), tail.size()) == 0) {
          v.resize(lt);
          break;
        }
    }
  }
  size_t b = v.find_first_not_of(" \t\r\n");
  return b == string::npos ? "" : v.substr(b);
}

Action plan_action(const ToolCall &call) {
  Action act;
  act.tool = call.name;
  auto fail = [&](const string &e) {
    act.error = e;
    act.argv.clear();
    return act;
  };
  if (call.name == kEditTask) return fail("Tasks can only be edited from chat.");
  if (call.name == kSwitchModel) return fail("Models can only be switched from chat.");
  if (chat_only(call.name)) return fail(call.name + " can only be used from chat.");
  const Tool *tool = nullptr;
  for (auto &t : kTools)
    if (call.name == t.name) tool = &t;
  if (!tool) return fail("Unknown tool: " + call.name);
  if (home().empty()) return fail("HOME is not set");

  string x, y, z;
  for (int n = 0; n < 3; n++) {
    const char *p = n == 2 ? tool->p3 : n ? tool->p2 : tool->p1;
    if (!p) break;
    auto it = call.args.find(p);
    bool content = !strcmp(p, "content") || !strcmp(p, "old_text") || !strcmp(p, "new_text");
    if (it == call.args.end() && !strcmp(p, "old_text")) continue;
    if (it == call.args.end() || (!content && trim(it->second).empty())) return fail(string("Missing argument: ") + p);
    for (unsigned char c : it->second)
      if ((c < 0x20 && c != '\n' && c != '\t' && c != '\r') || c == 0x7f) return fail(string("Invalid characters in ") + p);
    (n == 2 ? z : n ? y : x) = content ? it->second : trim(it->second);
  }

  const string &t = act.tool;
  auto launch = [&](const string &what, vector<string> argv, bool detach) {
    act.summary = what + ": " + cmdline(argv);
#ifdef _WIN32
    if (argv[0].rfind("/dev/dan/", 0) == 0) {
      if (argv[0] == "/dev/dan/xdg-open" && argv.size() == 2) act.summary = what + ": " + cmdline({argv[1]});
      else if (argv[0] == "/dev/dan/wpctl") act.summary = what + " (" + act.a + ")";
      else if (argv[0] == "/dev/dan/brightnessctl") act.summary = what;
    }
#endif
    act.argv = std::move(argv);
    act.detach = detach;
  };

  if (t == "open_app") {
    if (escalates(x)) return fail("Privilege escalation is not allowed");
    string label;
    vector<string> argv;
    if (!find_app(x, label, argv)) {
      string bin = which(x);
#ifdef _WIN32
      if (bin.rfind("/dev/dan/", 0) == 0) bin.clear();
#endif
      if (bin.empty()) return fail("No application named " + x);
      argv = {bin}, label = x;
    }
    if (escalates(join(argv, " "))) return fail("Privilege escalation is not allowed");
    act.a = label;
    launch("Launch " + label, argv, true);
  } else if (t == "run_command") {
    if (escalates(x)) return fail("Privilege escalation is not allowed");
    act.a = x;
    act.argv = {"/bin/sh", "-c", x};
#ifdef _WIN32
    act.summary = "Run in " + home() + " with cmd /c: " + x;
#else
    act.summary = "Run in " + home() + " with /bin/sh -c: " + x;
#endif
  } else if (t == "set_volume") {
    string l = lower(x);
    int n = percent(l);
    bool up = l == "up", down = l == "down", mute = l == "mute", unmute = l == "unmute";
    if (n < 0 && !up && !down && !mute && !unmute) return fail("Volume must be 0-100, up, down, mute or unmute");
    string pct = std::to_string(n) + "%", bin;
    act.a = l;
    if (!(bin = which("wpctl")).empty()) {
      const string sink = "@DEFAULT_AUDIO_SINK@";
      if (mute || unmute) launch("Change volume", {bin, "set-mute", sink, mute ? "1" : "0"}, false);
      else if (up) launch("Change volume", {bin, "set-volume", "-l", "1.0", sink, "5%+"}, false);
      else launch("Change volume", {bin, "set-volume", sink, down ? "5%-" : pct}, false);
    } else if (!(bin = which("pactl")).empty()) {
      const string sink = "@DEFAULT_SINK@";
      if (mute || unmute) launch("Change volume", {bin, "set-sink-mute", sink, mute ? "1" : "0"}, false);
      else launch("Change volume", {bin, "set-sink-volume", sink, up ? "+5%" : down ? "-5%" : pct}, false);
    } else if (!(bin = which("amixer")).empty()) {
      launch("Change volume", {bin, "sset", "Master", up ? "5%+" : down ? "5%-" : n >= 0 ? pct : l}, false);
    } else {
      return fail("No volume control found (wpctl, pactl or amixer)");
    }
  } else if (t == "set_brightness") {
    int n = percent(x);
    if (n < 0) return fail("Brightness must be 0-100");
    n = std::max(n, 10);  // never blank the screen
    act.a = std::to_string(n);
    string bin = which("brightnessctl");
    if (!bin.empty()) {
      launch("Set brightness to " + act.a + "%", {bin, "set", act.a + "%"}, false);
    } else if (!(bin = which("xrandr")).empty()) {
      string out = connected_output();
      if (out.empty()) return fail("No connected display found for xrandr");
      string f = std::to_string(n / 100) + "." + (n % 100 < 10 ? "0" : "") + std::to_string(n % 100);
      launch("Set brightness to " + act.a + "%", {bin, "--output", out, "--brightness", f}, false);
    } else {
      return fail("No brightness control found (brightnessctl or xrandr)");
    }
  } else {
    string &a = act.a = resolve(x);
    if (t == "open_file") {
      if (!exists(a)) return fail("No such file or folder: " + a);
      string bin = which("xdg-open");
      if (bin.empty()) return fail("xdg-open is not installed");
      launch("Open " + a, {bin, a}, true);
    } else if (t == "list_files") {
      if (!is_dir(a)) return fail("Not a folder: " + a);
      act.summary = "List the contents of " + a;
    } else if (t == "read_file") {
      if (!is_file(a)) return fail("Not a file: " + a);
      act.summary = "Read the file " + a;
    } else if (t == "edit_file" && y.empty() && !z.empty()) {
      // Small models often leave old_text empty when they mean to add text.
      return plan_action({"append_file", {{"path", x}, {"content", z}}});
    } else if (t == "edit_file") {
      if (!is_file(a)) return fail("Not a file: " + a);
      if (y.empty()) return fail("Missing argument: old_text");
      string text, err = load_text(a, text);
      if (!err.empty()) return fail(err);
      size_t k = text.find(y);
      if (k == string::npos) return fail("The text to replace was not found in " + a);
      if (text.find(y, k + 1) != string::npos) return fail("The text to replace appears more than once in " + a);
      act.b = y;
      act.c = z;
      act.summary = file_write_summary(act, a);
    } else if (t == "write_file" || t == "append_file") {
      if (exists(a) && !is_file(a)) return fail("Not a regular file: " + a);
      fs::path dir = fs::path(a).parent_path();
      bool make = !is_dir(dir.string());
      for (fs::path d = dir; make && !exists(d.string()); d = d.parent_path())
        if (exists(d.parent_path().string()) && !is_dir(d.parent_path().string()))
          return fail("Not a folder: " + d.parent_path().string());
      if (make && exists(dir.string())) return fail("Not a folder: " + dir.string());
      act.b = y;
      act.summary = t == "append_file" ? file_write_summary(act, a) : write_summary(a, y, exists(a), make);
    } else if (t == "create_folder") {
      if (exists(a)) return fail("Already exists: " + a);
      act.summary = "Create the folder " + a;
    } else if (t == "copy_file" || t == "move_file") {
      if (!exists(a)) return fail("No such file or folder: " + a);
      if (t == "move_file" && protected_path(a)) return fail("Refusing to move " + a);
      string b = resolve(y);
      if (is_dir(b)) b = resolve(b + "/" + fs::path(a).filename().string());
      if (exists(b)) return fail("Destination already exists: " + b);
      if (!is_dir(fs::path(b).parent_path().string())) return fail("Folder does not exist: " + fs::path(b).parent_path().string());
      if (b.rfind(a + "/", 0) == 0) return fail("Cannot put " + a + " inside itself");
      act.b = b;
      act.summary = (t == "copy_file" ? "Copy " : "Move ") + a + " to " + b;
    } else if (t == "delete_file") {
      if (protected_path(a)) return fail("Refusing to delete " + a);
      if (!exists(a)) return fail("No such file or folder: " + a);
      if (nonempty_dir(a)) return fail("Folder is not empty: " + a);
      std::error_code ec;
      act.summary = (is_dir(a) && !fs::is_symlink(a, ec) ? "Delete the empty folder " : "Delete the file ") + a;
    }
  }
  if (writes_file(t)) {
    if (act.b.size() + act.c.size() > kMaxWrite) return fail("File content is too long (limit " + std::to_string(kMaxWrite) + " bytes)");
  } else if (act.summary.size() > kMaxSummary) {
    return fail("Action is too long to review");
  }
  return act;
}

namespace {

string cap(string s) {
  if (s.size() <= kMaxOutput) return s;
  const string mark = "\n...(truncated)";
  size_t n = kMaxOutput - mark.size();
  while (n > 0 && ((unsigned char)s[n] & 0xC0) == 0x80) n--;
  return s.substr(0, n) + mark;
}

void child_exec(char *const *argv, const char *dir, int out) {
  sigset_t none;
  sigemptyset(&none);
  sigprocmask(SIG_SETMASK, &none, nullptr);
  signal(SIGPIPE, SIG_DFL);
  int null = open("/dev/null", O_RDWR);
  if (null < 0 || prctl(PR_SET_NO_NEW_PRIVS, 1, 0, 0, 0) != 0 || chdir(dir) != 0) return;
  if (out < 0) out = null;
  dup2(null, 0);
  dup2(out, 1);
  dup2(out, 2);
  if (null > 2) close(null);
  execvp(argv[0], argv);
}

void reap(pid_t pid, int *st) {
  while (waitpid(pid, st, 0) < 0 && errno == EINTR) {}
}

string run_detached(char *const *argv, const string &dir, const string &what) {
#ifdef _WIN32
  if (dan_spawn(argv, dir.c_str(), -1, DAN_DETACH) < 0) return "Error launching " + what + ": " + strerror(errno);
  return "Launched " + what;
#endif
  int fd[2];
  if (pipe2(fd, O_CLOEXEC) != 0) return string("Error: ") + strerror(errno);
  pid_t pid = fork();
  if (pid < 0) {
    close(fd[0]), close(fd[1]);
    return string("Error: ") + strerror(errno);
  }
  if (pid == 0) {
    close(fd[0]);
    if (setsid() >= 0) {
      pid_t g = fork();
      if (g > 0) _exit(0);
      if (g == 0) {
        for (int i = 3; i < 1024; i++)
          if (i != fd[1]) close(i);
        child_exec(argv, dir.c_str(), -1);
      }
    }
    int e = errno;
    (void)!write(fd[1], &e, sizeof e);
    _exit(0);
  }
  close(fd[1]);
  int st = 0, e = 0;
  reap(pid, &st);
  ssize_t n;
  while ((n = read(fd[0], &e, sizeof e)) < 0 && errno == EINTR) {}
  close(fd[0]);
  if (n == sizeof e) return "Error launching " + what + ": " + strerror(e);
  return "Launched " + what;
}

string run_captured(char *const *argv, const string &dir) {
  int fd[2];
  if (pipe2(fd, O_CLOEXEC) != 0) return string("Error: ") + strerror(errno);
#ifdef _WIN32
  pid_t pid = dan_spawn(argv, dir.c_str(), fd[1]);
#else
  pid_t pid = fork();
#endif
  if (pid < 0) {
    close(fd[0]), close(fd[1]);
    return string("Error: ") + strerror(errno);
  }
  if (pid == 0) {
    setpgid(0, 0);
    close(fd[0]);
    for (int i = 3; i < 1024; i++)
      if (i != fd[1]) close(i);
    child_exec(argv, dir.c_str(), fd[1]);
    const char *msg = strerror(errno);
    (void)!write(2, msg, strlen(msg));
    _exit(127);
  }
  setpgid(pid, pid);
  close(fd[1]);
  using clock = std::chrono::steady_clock;
  auto deadline = clock::now() + std::chrono::milliseconds(kTimeoutMs);
  string out;
  bool timeout = false, exited = false, eof = false;
  int st = 0;
  char buf[4096];
  while (!(eof && exited)) {
    auto left = std::chrono::duration_cast<std::chrono::milliseconds>(deadline - clock::now()).count();
    if (left <= 0) {
      timeout = true;
      break;
    }
    if (!exited) {
      siginfo_t si{};
      if (waitid(P_PID, pid, &si, WEXITED | WNOHANG | WNOWAIT) == 0 && si.si_pid == pid) {
        exited = true;
        kill(-pid, SIGKILL);  // release background children still holding the pipe
      }
    }
    if (eof) {
      usleep(10000);
      continue;
    }
    pollfd p{fd[0], POLLIN, 0};
    int r = poll(&p, 1, (int)std::min<long long>(left, 50));
    if (r < 0 && errno != EINTR) eof = true;
    if (r <= 0) continue;
    ssize_t n = read(fd[0], buf, sizeof buf);
    if (n > 0) {
      if (out.size() <= kMaxOutput) out.append(buf, n);
    } else if (n == 0 || errno != EINTR) {
      eof = true;
    }
  }
  close(fd[0]);
  kill(-pid, SIGKILL);
  reap(pid, &st);
#ifdef _WIN32
  out.erase(std::remove(out.begin(), out.end(), '\r'), out.end());
#endif
  out = cap(trim(out));
  string status;
  if (timeout) status = "[timed out after 20 seconds]";
  else if (WIFEXITED(st) && WEXITSTATUS(st)) status = "[exit code " + std::to_string(WEXITSTATUS(st)) + "]";
  else if (WIFSIGNALED(st)) status = "[killed by signal " + std::to_string(WTERMSIG(st)) + "]";
  if (status.empty()) return out.empty() ? "Done (no output)" : out;
  if (out.empty()) return status;
  if (out.size() + status.size() + 1 > kMaxOutput) out.resize(kMaxOutput - status.size() - 1);
  return out + "\n" + status;
}

string read_text(const string &p) {
  int fd = open(p.c_str(), O_RDONLY | O_NONBLOCK | O_CLOEXEC);
  if (fd < 0) return "Error: " + p + ": " + strerror(errno);
  struct stat st;
  if (fstat(fd, &st) != 0 || !S_ISREG(st.st_mode)) {
    close(fd);
    return "Error: not a file: " + p;
  }
  auto fill = [&](string &s, off_t at) {
    size_t got = 0;
    while (got < s.size()) {
      ssize_t n = pread(fd, &s[got], s.size() - got, at + (off_t)got);
      if (n < 0 && errno == EINTR) continue;
      if (n <= 0) break;
      got += n;
    }
    s.resize(got);
  };
  string s(kMaxRead + 1, '\0');
  fill(s, 0);
  if (s.size() <= kMaxRead) {
    close(fd);
    if (binary(s, false)) return "Error: " + p + " looks like a binary file";
    return s.empty() ? "(empty file)" : s;
  }
  // Long files keep their beginning and their end.
  const string mark = "\n...(middle of the file skipped)...\n";
  size_t half = (kMaxRead - mark.size()) / 2;
  string head = s.substr(0, half), tail(half, '\0');
  fill(tail, st.st_size - (off_t)half);
  close(fd);
  size_t h = head.size();
  while (h > 0 && ((unsigned char)s[h] & 0xC0) == 0x80) h--;
  head.resize(h);
  size_t k = 0;
  while (k < tail.size() && ((unsigned char)tail[k] & 0xC0) == 0x80) k++;
  tail.erase(0, k);
  if (binary(head, false) || binary(tail, false)) return "Error: " + p + " looks like a binary file";
  return head + mark + tail;
}

string write_all(int fd, const string &data) {
  for (size_t off = 0; off < data.size();) {
    ssize_t n = write(fd, data.data() + off, data.size() - off);
    if (n < 0 && errno == EINTR) continue;
    if (n <= 0) return strerror(errno);
    off += n;
  }
  return "";
}

string write_text(const string &p, const string &data, bool overwrite) {
  int fd = open(p.c_str(), O_WRONLY | O_CREAT | O_CLOEXEC | (overwrite ? O_TRUNC : O_EXCL), 0644);
  if (fd < 0) return "Error: " + p + ": " + strerror(errno);
  size_t off = 0;
  while (off < data.size()) {
    ssize_t n = write(fd, data.data() + off, data.size() - off);
    if (n < 0 && errno == EINTR) continue;
    if (n <= 0) {
      string e = strerror(errno);
      close(fd);
      return "Error: " + p + ": " + e;
    }
    off += n;
  }
  if (close(fd) != 0) return "Error: " + p + ": " + strerror(errno);
  return "Wrote " + std::to_string(data.size()) + " bytes to " + p;
}

}  // namespace

string run_action(const Action &act) {
  if (getuid() == 0 || geteuid() == 0) return "Error: refusing to run actions as root";
  if (!act.error.empty()) return cap("Error: " + act.error);
  if (act.tool == kEditTask) return "Error: tasks can only be edited from chat.";
  if (act.tool == kSwitchModel) return "Error: models can only be switched from chat.";
  if (chat_only(act.tool)) return "Error: " + act.tool + " can only be used from chat.";
  string h = home();
  if (h.empty()) return "Error: HOME is not set";

  if (!act.argv.empty()) {
    if ((act.tool == "run_command" || act.tool == "open_app") && escalates(join(act.argv, " ")))
      return "Error: privilege escalation is not allowed";
    vector<char *> argv;
    for (auto &a : act.argv) argv.push_back(const_cast<char *>(a.c_str()));
    argv.push_back(nullptr);
    return cap(act.detach ? run_detached(argv.data(), h, act.a.empty() ? act.argv[0] : act.a)
                          : run_captured(argv.data(), h));
  }

  const string &t = act.tool, &a = act.a, &b = act.b;
  if (a.empty() || a[0] != '/') return "Error: invalid action";
  std::error_code ec;
  string done;
  if (t == "list_files") {
    vector<string> names;
    for (fs::directory_iterator it(a, ec), end; !ec && it != end; it.increment(ec)) {
      std::error_code e2;
      names.push_back(it->path().filename().string() + (it->is_directory(e2) ? "/" : ""));
    }
    if (ec) return "Error: " + a + ": " + ec.message();
    std::sort(names.begin(), names.end());
    return cap(names.empty() ? "(empty folder)" : join(names, "\n"));
  } else if (t == "read_file") {
    done = read_text(a);
    return done;
  } else if (t == "append_file") {
    fs::path dir = fs::path(a).parent_path();
    if (!is_dir(dir.string())) {
      fs::create_directories(dir, ec);
      if (ec) return cap("Error: " + dir.string() + ": " + ec.message());
    }
    string text;
    if (exists(a)) {
      string err = load_text(a, text);
      if (!err.empty()) return cap("Error: " + err);
    }
    string add = b;
    if (!text.empty() && text.back() != '\n' && !add.empty() && add[0] != '\n') add = "\n" + add;
    if (text.size() + add.size() > kMaxEdit) return cap("Error: " + a + " is too large to append to");
    int fd = open(a.c_str(), O_WRONLY | O_CREAT | O_APPEND | O_CLOEXEC, 0644);
    if (fd < 0) return cap("Error: " + a + ": " + strerror(errno));
    string err = write_all(fd, add);
    if (close(fd) != 0 && err.empty()) err = strerror(errno);
    if (!err.empty()) return cap("Error: " + a + ": " + err);
    done = "Appended " + std::to_string(add.size()) + " bytes to " + a;
  } else if (t == "edit_file") {
    string text, err = load_text(a, text);
    if (!err.empty()) return cap("Error: " + err);
    size_t k = b.empty() ? string::npos : text.find(b);
    if (k == string::npos || text.find(b, k + 1) != string::npos)
      return cap("Error: " + a + " changed, so the edit was not applied");
    text.replace(k, b.size(), act.c);
    if (text.size() > kMaxEdit) return cap("Error: " + a + " would be too large");
    done = write_text(a, text, true);
    if (done.rfind("Error: ", 0) != 0) done = "Edited " + a;
  } else if (t == "write_file") {
    bool over = act.summary.rfind("Overwrite", 0) == 0;
    fs::path dir = fs::path(a).parent_path();
    if (!over && !is_dir(dir.string())) {
      fs::create_directories(dir, ec);
      if (ec) return cap("Error: " + dir.string() + ": " + ec.message());
    }
    done = write_text(a, b, over);
  } else if (t == "create_folder") {
    if (exists(a)) return "Error: already exists: " + a;
    fs::create_directories(a, ec);
    done = "Created folder " + a;
  } else if (t == "copy_file" || t == "move_file") {
    if (b.empty() || b[0] != '/') return "Error: invalid action";
    if (exists(b)) return "Error: destination already exists: " + b;
    auto opts = fs::copy_options::recursive | fs::copy_options::copy_symlinks;
    if (t == "copy_file") {
      fs::copy(a, b, opts, ec);
      done = "Copied " + a + " to " + b;
    } else {
      if (protected_path(a)) return "Error: refusing to move " + a;
      fs::rename(a, b, ec);
      if (ec == std::errc::cross_device_link) {
        ec.clear();
        fs::copy(a, b, opts, ec);
        if (!ec) fs::remove_all(a, ec);
      }
      done = "Moved " + a + " to " + b;
    }
  } else if (t == "delete_file") {
    if (protected_path(a)) return "Error: refusing to delete " + a;
    if (!fs::remove(a, ec) && !ec) return "Error: no such file or folder: " + a;
    done = "Deleted " + a;
  } else {
    return "Error: unknown action " + t;
  }
  return cap(ec ? "Error: " + ec.message() : done);
}
