#include "todo.h"
#include "store.h"

#include <algorithm>
#include <cctype>
#include <cstdio>
#include <cstdlib>
#include <filesystem>
#include <map>
#include <set>
#include <sstream>

namespace fs = std::filesystem;
using std::string;

namespace {

bool digit(char c) { return c >= '0' && c <= '9'; }
bool alpha(char c) { return std::isalpha((unsigned char)c) || (unsigned char)c >= 0x80; }

// Reads a number at s[i], advancing i. Returns -1 if there is none.
int number_at(const string &s, size_t &i) {
  size_t b = i;
  while (i < s.size() && digit(s[i])) i++;
  if (i == b || i - b > 6) return -1;
  return std::atoi(s.substr(b, i - b).c_str());
}

bool is_log_header(const string &line) {
  string l = lower(trim(line));
  size_t k = l.find_first_not_of("#*=-_ \t");
  if (k == string::npos) return false;
  l = l.substr(k);
  while (!l.empty() && string(":#*=-_ \t").find(l.back()) != string::npos) l.pop_back();
  for (const char *h : {"change log", "changelog", "change-log", "changes log", "changes", "log", "progress log"})
    if (l == h) return true;
  return false;
}

// Parses "12. text" or "12) text". `prefix` receives everything up to the text.
bool parse_item(const string &line, int &num, string &text, string *prefix = nullptr) {
  size_t i = line.find_first_not_of(" \t");
  if (i == string::npos) return false;
  num = number_at(line, i);
  if (num < 0 || i >= line.size() || (line[i] != '.' && line[i] != ')')) return false;
  i++;
  if (i < line.size() && line[i] != ' ' && line[i] != '\t') return false;
  size_t t = line.find_first_not_of(" \t", i);
  if (t == string::npos) t = line.size();
  if (prefix) *prefix = line.substr(0, t);
  text = trim(line.substr(t));
  return true;
}

// The item number a change log line refers to, or -1.
int logged_number(const string &line) {
  string l = lower(line);
  for (const char *w : {"to-do", "todo", "to do", "task", "item", "step", "#"}) {
    for (size_t k = l.find(w); k != string::npos; k = l.find(w, k + 1)) {
      size_t i = k + string(w).size();
      while (i < l.size() && (l[i] == ' ' || l[i] == '#' || l[i] == ':')) i++;
      if (l.compare(i, 7, "number ") == 0) i += 7;
      int n = number_at(l, i);
      if (n >= 0) return n;
    }
  }
  size_t i = l.find_first_not_of(" \t-*[");
  if (i == string::npos) return -1;
  for (const char *w : {"finished ", "completed ", "done ", "fixed "})
    if (l.compare(i, string(w).size(), w) == 0) {
      i += string(w).size();
      break;
    }
  int n = number_at(l, i);
  if (n < 0) return -1;
  if (i < l.size() && (l[i] == '-' || l[i] == '/' || l[i] == ':') && i + 1 < l.size() && digit(l[i + 1])) return -1;
  return n;
}

bool pending_line(const string &line) {
  string l = lower(trim(line));
  size_t k = l.find_first_not_of("-* \t");
  if (k == string::npos) return true;
  l = l.substr(k);
  return l.rfind("to do:", 0) == 0 || l.rfind("todo:", 0) == 0 || l.rfind("to-do:", 0) == 0 ||
         l.rfind("pending", 0) == 0 || l.rfind("next:", 0) == 0;
}

string words_of(const string &s) {
  string o;
  for (unsigned char c : lower(s)) {
    if (std::isalnum(c) || c >= 0x80) o += (char)c;
    else if (!o.empty() && o.back() != ' ') o += ' ';
  }
  return trim(o);
}

// The words of an item that carry its meaning.
std::set<string> key_words(const string &s) {
  std::set<string> out;
  std::istringstream in(words_of(s));
  string w;
  while (in >> w) {
    if (w.size() < 2) continue;
    bool skip = false;
    for (const char *f : {"a", "an", "the", "to", "do", "of", "for", "in", "on", "at", "by", "with", "and", "or",
                          "that", "which", "is", "are", "be", "it", "its", "as", "from", "into", "this", "add",
                          "adding", "create", "make", "implement", "write", "build", "new", "todo", "task", "item"})
      if (w == f) skip = true;
    if (skip) continue;
    if (w.size() > 3 && w.back() == 's' && w[w.size() - 2] != 's') w.pop_back();
    out.insert(w);
  }
  return out;
}

size_t shared(const std::set<string> &a, const std::set<string> &b) {
  size_t n = 0;
  for (auto &w : a) n += b.count(w);
  return n;
}

bool similar(const string &x, const string &y) {
  if (words_of(x) == words_of(y)) return true;
  auto a = key_words(x), b = key_words(y);
  if (a.empty() || b.empty()) return false;
  size_t n = shared(a, b), lo = std::min(a.size(), b.size()), hi = std::max(a.size(), b.size());
  return n == hi || (n >= 2 && n * 4 >= lo * 3 && n * 2 >= hi);
}

string clean_item(string s) {
  s = trim(s);
  for (const char *q : {"**", "`", "\""}) {
    string m = q;
    if (s.size() >= 2 * m.size() && s.compare(0, m.size(), m) == 0 && s.compare(s.size() - m.size(), m.size(), m) == 0)
      s = trim(s.substr(m.size(), s.size() - 2 * m.size()));
  }
  int n;
  string rest;
  if (parse_item(s, n, rest)) s = rest;
  size_t i = 0;
  if (number_at(s, i) >= 0 && i < s.size() && (s[i] == ' ' || s[i] == ':')) s = trim(s.substr(i + 1));
  if (s.size() > 2 && s.front() == '<' && s.back() == '>') s = trim(s.substr(1, s.size() - 2));
  return s;
}

}  // namespace

const TodoItem *Plan::next() const {
  for (auto &it : items)
    if (!it.done) return &it;
  return nullptr;
}

const TodoItem *Plan::find(int num) const {
  for (auto &it : items)
    if (it.num == num) return &it;
  return nullptr;
}

string Plan::text() const {
  string o;
  for (size_t i = 0; i < lines.size(); i++) {
    o += lines[i];
    if (i + 1 < lines.size() || trailing_newline) o += '\n';
  }
  return o;
}

string Plan::intro() const {
  string o;
  size_t end = items.empty() ? log : items.front().line;
  for (size_t i = 0; i < end; i++) o += lines[i] + "\n";
  o = trim(o);
  return o.size() > 400 ? o.substr(0, 400) : o;
}

string Plan::listing(size_t max_bytes) const {
  string done, todo;
  for (auto it = items.rbegin(); it != items.rend(); ++it) {
    if (!it->done) continue;
    string l = "- " + it->text + "\n";
    if (done.size() + l.size() > max_bytes / 3) break;
    done = l + done;
  }
  for (auto &it : items) {
    if (it.done) continue;
    string l = std::to_string(it.num) + ". " + it.text + "\n";
    if (todo.size() + l.size() > max_bytes - max_bytes / 3) {
      todo += "...\n";
      break;
    }
    todo += l;
  }
  return "Finished to-dos:\n" + (done.empty() ? "(none)\n" : done) + "\nRemaining to-dos:\n" +
         (todo.empty() ? "(none)\n" : todo);
}

Plan parse_plan(const string &content) {
  Plan p;
  if (content.empty()) return p;
  p.trailing_newline = content.back() == '\n';
  size_t b = 0;
  while (b < content.size()) {
    size_t e = content.find('\n', b);
    if (e == string::npos) e = content.size();
    p.lines.push_back(content.substr(b, e - b));
    b = e + 1;
  }
  p.log = p.lines.size();
  for (size_t i = 0; i < p.lines.size(); i++) {
    if (is_log_header(p.lines[i])) {
      p.log = i;
      break;
    }
    TodoItem it;
    if (parse_item(p.lines[i], it.num, it.text) && !p.find(it.num)) {
      it.line = i;
      string l = lower(it.text);
      it.done = l.rfind("[x]", 0) == 0 || l.rfind("~~", 0) == 0;
      p.max_num = std::max(p.max_num, it.num);
      p.items.push_back(it);
    }
  }
  for (size_t i = p.log + 1; i < p.lines.size(); i++) {
    int n = logged_number(p.lines[i]);
    if (n < 0) continue;
    p.max_num = std::max(p.max_num, n);
    if (pending_line(p.lines[i])) continue;
    for (auto &it : p.items)
      if (it.num == n) it.done = true;
  }
  return p;
}

void log_done(Plan &p, const TodoItem &item, const string &file, const string &when) {
  if (p.log == p.lines.size()) {
    if (!p.lines.empty() && !trim(p.lines.back()).empty()) p.lines.push_back("");
    p.log = p.lines.size();
    p.lines.push_back("Change log:");
  }
  p.lines.push_back("- Finished to-do " + std::to_string(item.num) + ": " + item.text + " -> " + file + " (" + when + ")");
  p.trailing_newline = true;
  for (auto &it : p.items)
    if (it.num == item.num) it.done = true;
}

string check_todo_text(const string &text) {
  string t = trim(text);
  if (t.empty()) return "the item is empty";
  if (t.size() > 200) return "the item is too long";
  for (unsigned char c : t)
    if (c < 0x20 || c == 0x7f) return "the item has unsupported characters";
  if (is_log_header(t)) return "the item looks like a change log heading";
  for (const char *kw : {" ADD ", " CHANGE ", " REMOVE ", " NONE"})
    if (t.find(kw) != string::npos) return "only one edit is allowed at a time";
  for (const char *ph : {"<new", "<number", "<description", "<text", "<item", "<to-do", "<todo"})
    if (lower(t).find(ph) != string::npos) return "the item looks like a placeholder";
  if (lower(t).rfind("[x]", 0) == 0 || t.rfind("~~", 0) == 0) return "the item is marked as finished";
  std::istringstream in(words_of(t));
  string w;
  int words = 0;
  while (in >> w) {
    if (w.size() < 2 || !std::all_of(w.begin(), w.end(), alpha)) continue;
    bool filler = false;
    for (const char *f : {"to", "do", "todo", "task", "tasks", "item", "items", "step", "number", "no", "the", "a",
                          "an", "new", "next", "add", "adding", "one", "two", "three", "four", "five", "six", "seven", "eight",
                          "nine", "ten", "first", "second", "third", "and", "of", "is", "for", "in", "on",
                          "done", "finished", "complete", "completed", "finish", "description", "text", "none"})
      if (w == f) filler = true;
    if (!filler) words++;
  }
  if (words < 2) return "the item needs a real description";
  return "";
}

TodoEdit apply_todo_edit(Plan &p, const string &reply, string &message) {
  auto reject = [&](const string &why) {
    message = "Ignored a to-do list edit: " + why + ".";
    return TodoEdit::Rejected;
  };
  // Only a reply made of a single instruction line is trusted.
  std::istringstream in(reply);
  string line, cmd, rest;
  int found = 0, other = 0;
  while (std::getline(in, line)) {
    string l = trim(line);
    if (l.empty() || l.rfind("```", 0) == 0) continue;
    size_t k = l.find_first_not_of("-*>` \t");
    if (k == string::npos) continue;
    l = l.substr(k);
    while (!l.empty() && (l.back() == '`' || l.back() == '*')) l.pop_back();
    size_t e = 0;
    while (e < l.size() && std::isalpha((unsigned char)l[e])) e++;
    string w = lower(l.substr(0, e));
    if (w != "none" && w != "add" && w != "change" && w != "remove") {
      other++;
      continue;
    }
    if (++found == 1) {
      cmd = w;
      size_t s = l.find_first_not_of(": \t", e);
      rest = s == string::npos ? "" : trim(l.substr(s));
    }
  }
  if (!found) return reject("no ADD, CHANGE, REMOVE or NONE instruction");
  if (found > 1) return reject("only one edit is allowed at a time");
  if (cmd == "none") {
    message = "To-do list unchanged.";
    return TodoEdit::None;
  }
  if (other) return reject("the reply was not a single instruction");

  string log_before;
  for (size_t i = p.log; i < p.lines.size(); i++) log_before += p.lines[i] + "\n";
  Plan q = p;

  auto duplicate = [&](const string &t, int except) {
    for (auto &it : p.items)
      if (it.num != except && similar(it.text, t)) return true;
    return false;
  };

  if (cmd == "add") {
    string t = clean_item(rest);
    string why = check_todo_text(t);
    if (!why.empty()) return reject(why);
    if (duplicate(t, -1)) return reject("that item is already on the list");
    if (p.items.size() >= 100) return reject("the list is full");
    int num = p.max_num + 1;
    string prefix = std::to_string(num) + ". ";
    size_t at = p.log;
    if (!p.items.empty()) {
      const TodoItem &last = p.items.back();
      int n;
      string tmp, pre;
      parse_item(p.lines[last.line], n, tmp, &pre);
      size_t d = pre.find_first_of("0123456789");
      size_t e = d;
      while (e < pre.size() && digit(pre[e])) e++;
      prefix = pre.substr(0, d) + std::to_string(num) + pre.substr(e);
      if (prefix.back() != ' ' && prefix.back() != '\t') prefix += ' ';
      at = last.line + 1;
    } else {
      while (at > 0 && trim(p.lines[at - 1]).empty()) at--;
    }
    q.lines.insert(q.lines.begin() + at, prefix + t);
    if (at <= q.log) q.log++;
    message = "Added to-do " + std::to_string(num) + ": " + t;
  } else {
    size_t i = 0;
    string l = lower(rest);
    for (const char *w : {"to-do ", "todo ", "item ", "task ", "#"})
      if (l.rfind(w, 0) == 0) {
        i = string(w).size();
        break;
      }
    int num = number_at(rest, i);
    const TodoItem *it = num < 0 ? nullptr : p.find(num);
    if (!it) return reject("no such item");
    if (it->done) return reject("to-do " + std::to_string(num) + " is already finished");
    if (cmd == "remove") {
      if (rest.find_first_not_of(".) \t", i) != string::npos) return reject("REMOVE takes only an item number");
      if (p.items.size() <= 1) return reject("the last item cannot be removed");
      q.lines.erase(q.lines.begin() + it->line);
      q.log--;
      message = "Removed to-do " + std::to_string(num) + ": " + it->text;
    } else {
      size_t s = rest.find_first_not_of(".):, \t-", i);
      string t = s == string::npos ? "" : rest.substr(s);
      if (lower(t).rfind("to ", 0) == 0) t = t.substr(3);
      t = clean_item(t);
      string why = check_todo_text(t);
      if (!why.empty()) return reject(why);
      if (duplicate(t, num)) return reject("that item is already on the list");
      auto before = key_words(it->text), after = key_words(t);
      if (words_of(t) == words_of(it->text) || before == after) {
        message = "To-do list unchanged.";
        return TodoEdit::None;
      }
      if (!before.empty() && !shared(before, after)) return reject("the new wording is unrelated to that item");
      int n;
      string tmp, pre;
      parse_item(p.lines[it->line], n, tmp, &pre);
      if (pre.back() != ' ' && pre.back() != '\t') pre += ' ';
      q.lines[it->line] = pre + t;
      message = "Changed to-do " + std::to_string(num) + " to: " + t;
    }
  }

  string log_after;
  for (size_t i = q.log; i < q.lines.size(); i++) log_after += q.lines[i] + "\n";
  if (log_after != log_before) return reject("it would change the change log");
  Plan again = parse_plan(q.text());
  if (again.log != q.log) return reject("it would change the change log");
  p = again;
  return TodoEdit::Applied;
}

string todo_output(const string &reply) {
  string best;
  for (size_t b = reply.find("```"); b != string::npos;) {
    size_t nl = reply.find('\n', b);
    if (nl == string::npos) break;
    size_t e = reply.find("```", nl + 1);
    string block = reply.substr(nl + 1, e == string::npos ? string::npos : e - nl - 1);
    if (block.size() > best.size()) best = block;
    if (e == string::npos) break;
    b = reply.find("```", e + 3);
  }
  string out = best.empty() ? reply : best;
  size_t s = out.find_first_not_of("\r\n");
  if (s == string::npos) return "";
  out = out.substr(s);
  while (!out.empty() && std::isspace((unsigned char)out.back())) out.pop_back();
  return out.empty() ? "" : out + "\n";
}

string check_todo_output(const string &out, const TodoItem &item) {
  string t = trim(out);
  if (t.size() < 40) return "the output was too short";
  string w = words_of(t), iw = words_of(item.text);
  size_t k = w.find(iw);
  if (!iw.empty() && k != string::npos) w.erase(k, iw.size());
  int letters = 0;
  for (char c : w) letters += alpha(c);
  if (letters < 20) return "the output only repeated the to-do";
  for (unsigned char c : t)
    if ((c < 0x20 && c != '\n' && c != '\t' && c != '\r') || c == 0x7f) return "the output has unsupported characters";
  if (out.size() > 60000) return "the output was too long";
  return "";
}

string todo_filename(const TodoItem &item, const string &ext) {
  string slug;
  int words = 0;
  std::istringstream in(lower(item.text));
  string w;
  while (in >> w && words < 4) {
    string c;
    for (unsigned char ch : w)
      if (ch < 0x80 && std::isalnum(ch)) c += (char)ch;
    if (c.empty() || c == "a" || c == "an" || c == "the" || c == "to" || c == "for" || c == "of" || c == "with" ||
        c == "and")
      continue;
    slug += "_" + c.substr(0, 16);
    words++;
  }
  char n[16];
  std::snprintf(n, sizeof n, "%02d", item.num);
  return n + slug + ext;
}

string guess_todo_ext(const string &folder, const string &hint) {
  std::map<string, int> count;
  std::error_code ec;
  for (fs::directory_iterator it(folder, ec), end; !ec && it != end; it.increment(ec)) {
    string e = lower(it->path().extension().string());
    if (!todo_language(e).empty()) count[e]++;
  }
  string best;
  int most = 0;
  for (auto &kv : count)
    if (kv.second > most) best = kv.first, most = kv.second;
  if (!best.empty()) return best;
  string h = " " + words_of(hint) + " ";
  if (h.find(" python ") != string::npos || h.find(" pygame ") != string::npos) return ".py";
  if (h.find(" javascript ") != string::npos) return ".js";
  if (h.find(" rust ") != string::npos) return ".rs";
  if (fs::exists(fs::path(folder) / "venv" / "pyvenv.cfg", ec) || fs::exists(fs::path(folder) / ".venv" / "pyvenv.cfg", ec))
    return ".py";
  return ".txt";
}

string todo_language(const string &ext) {
  static const std::map<string, string> langs = {{".py", "Python"}, {".js", "JavaScript"}, {".ts", "TypeScript"},
                                                 {".c", "C"},       {".cpp", "C++"},       {".cc", "C++"},
                                                 {".cs", "C#"},     {".java", "Java"},     {".rs", "Rust"},
                                                 {".go", "Go"},     {".lua", "Lua"},       {".gd", "GDScript"},
                                                 {".rb", "Ruby"},   {".sh", "shell"},      {".html", "HTML"}};
  auto it = langs.find(ext);
  return it == langs.end() ? "" : it->second;
}
