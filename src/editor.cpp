#include "editor.h"

#include "store.h"

#include <algorithm>
#include <cctype>
#include <cstdio>
#include <filesystem>
#include <fstream>
#include <sstream>
#include <sys/stat.h>
#include <unistd.h>

using std::string;

static size_t back1(const string &s, size_t i) {
  if (!i) return 0;
  i--;
  while (i && ((unsigned char)s[i] & 0xC0) == 0x80) i--;
  return i;
}
static size_t fwd1(const string &s, size_t i) {
  if (i >= s.size()) return s.size();
  i++;
  while (i < s.size() && ((unsigned char)s[i] & 0xC0) == 0x80) i++;
  return i;
}

bool Editor::open(const string &file, string &error) {
  std::error_code ec;
  std::filesystem::path p = std::filesystem::weakly_canonical(file, ec);
  if (ec) p = file;
  string data;
  if (std::filesystem::exists(p, ec)) {
    if (!std::filesystem::is_regular_file(p, ec)) return error = file + " is not a file.", false;
    if (std::filesystem::file_size(p, ec) > (2u << 20)) return error = file + " is larger than 2 MB.", false;
    std::ifstream f(p, std::ios::binary);
    if (!f) return error = "Could not open " + file + ".", false;
    std::ostringstream o;
    o << f.rdbuf();
    data = o.str();
    if (data.find('\0') != string::npos) return error = file + " is not a text file.", false;
  } else if (!std::filesystem::is_directory(p.parent_path(), ec)) {
    return error = "There is no folder for " + file + ".", false;
  }
  *this = Editor();
  path = p.string();
  size_t nl = std::count(data.begin(), data.end(), '\n'), pairs = 0;
  for (size_t i = data.find("\r\n"); i != string::npos; i = data.find("\r\n", i + 2)) pairs++;
  crlf = pairs && pairs == nl;
  if (crlf) {
    string o;
    o.reserve(data.size());
    for (size_t i = 0; i < data.size(); i++)
      if (!(data[i] == '\r' && i + 1 < data.size() && data[i + 1] == '\n')) o += data[i];
    data.swap(o);
  }
  text = saved = data;
  return true;
}

string Editor::save() {
  if (path.empty()) return "Open a file first.";
  string data = text;
  if (crlf) {
    data.clear();
    for (char c : text) {
      if (c == '\n') data += '\r';
      data += c;
    }
  }
  struct stat st {};
  bool had = stat(path.c_str(), &st) == 0;
  if (had && access(path.c_str(), W_OK) != 0) return path + " is read-only.";
  string tmp = path + ".dan-tmp";
  {
    std::ofstream f(tmp, std::ios::binary | std::ios::trunc);
    f << data;
    f.close();
    if (!f) {
      std::remove(tmp.c_str());
      return "Could not save " + path + ".";
    }
  }
  if (had) chmod(tmp.c_str(), st.st_mode & 0777);
  if (std::rename(tmp.c_str(), path.c_str()) != 0) {
    std::remove(tmp.c_str());
    return "Could not save " + path + ".";
  }
  saved = text;
  return "";
}

void Editor::move(size_t at, bool extend) {
  cur = std::min(at, text.size());
  if (!extend) anchor = cur;
}

void Editor::replace(size_t a, size_t b, const string &s) {
  if (a == b && s.empty()) return;
  undo.push_back({text, cur});
  if (undo.size() > std::max<size_t>(5, std::min<size_t>(100, (16u << 20) / (text.size() + 1)))) undo.erase(undo.begin());
  redo.clear();
  text.replace(a, b - a, s);
  cur = anchor = a + s.size();
}

void Editor::indent() {
  string unit = text.find("\n\t") != string::npos ? "\t" : "    ";
  if (!selected() || selection().find('\n') == string::npos) return insert(unit);
  size_t a = line_start(from()), b = line_end(to() > from() && text[to() - 1] == '\n' ? to() - 1 : to());
  string o = unit;
  for (size_t i = a; i < b; i++) {
    o += text[i];
    if (text[i] == '\n') o += unit;
  }
  replace(a, b, o);
  anchor = a;
}

void Editor::newline() {
  size_t s = line_start(from()), e = s;
  while (e < from() && (text[e] == ' ' || text[e] == '\t')) e++;
  string ind = text.substr(s, e - s);
  size_t k = from();
  while (k > s && (text[k - 1] == ' ' || text[k - 1] == '\t')) k--;
  if (k > s && (text[k - 1] == '{' || text[k - 1] == ':' || text[k - 1] == '(' || text[k - 1] == '['))
    ind += ind.find('\t') != string::npos ? "\t" : "    ";
  insert("\n" + ind);
}

void Editor::backspace() {
  if (selected()) insert("");
  else if (cur) replace(back1(text, cur), cur, "");
}

void Editor::erase_next() {
  if (selected()) insert("");
  else if (cur < text.size()) replace(cur, fwd1(text, cur), "");
}

bool Editor::step_back() {
  if (undo.empty()) return false;
  redo.push_back({text, cur});
  text = undo.back().first, cur = anchor = undo.back().second;
  undo.pop_back();
  return true;
}

bool Editor::step_fwd() {
  if (redo.empty()) return false;
  undo.push_back({text, cur});
  text = redo.back().first, cur = anchor = redo.back().second;
  redo.pop_back();
  return true;
}

size_t Editor::line_start(size_t at) const {
  if (!at) return 0;
  size_t n = text.rfind('\n', at - 1);
  return n == string::npos ? 0 : n + 1;
}
size_t Editor::line_end(size_t at) const {
  size_t n = text.find('\n', at);
  return n == string::npos ? text.size() : n;
}
int Editor::line_of(size_t at) const { return (int)std::count(text.begin(), text.begin() + std::min(at, text.size()), '\n'); }
size_t Editor::line_at(int n) const {
  size_t at = 0;
  for (; n > 0; n--) {
    size_t e = text.find('\n', at);
    if (e == string::npos) break;
    at = e + 1;
  }
  return at;
}
int Editor::col_of(size_t at) const {
  int c = 0;
  for (size_t i = line_start(at); i < at; i = fwd1(text, i)) c = text[i] == '\t' ? (c / 4 + 1) * 4 : c + 1;
  return c;
}
size_t Editor::at_col(size_t start, int col) const {
  int c = 0;
  size_t i = start;
  while (i < text.size() && text[i] != '\n') {
    int n = text[i] == '\t' ? (c / 4 + 1) * 4 : c + 1;
    if (n > col) break;
    c = n, i = fwd1(text, i);
  }
  return i;
}
void Editor::vertical(int n, bool extend) {
  int col = col_of(cur), l = line_of(cur) + n;
  if (l < 0) return move(0, extend);
  if (l >= lines()) return move(text.size(), extend);
  move(at_col(line_at(l), col), extend);
}

string code_prompt(const string &file, const string &before, const string &section, const string &after, const string &ask) {
  string o = "File: " + file + "\n";
  if (!before.empty()) o += "Code before the section (do not change):\n```\n" + before + "\n```\n";
  o += "Section to edit:\n```\n" + section + "\n```\n";
  if (!after.empty()) o += "Code after the section (do not change):\n```\n" + after + "\n```\n";
  return o + "Request: " + ask + "\nReply with only the new version of the section inside one code block.";
}

static string lead_ws(const string &s, size_t at) {
  size_t e = at;
  while (e < s.size() && (s[e] == ' ' || s[e] == '\t')) e++;
  return s.substr(at, e - at);
}

string code_reply(const string &reply, const string &original) {
  string r = reply;
  size_t a = r.find("```");
  if (a != string::npos) {
    size_t s = r.find('\n', a);
    if (s == string::npos) return "";
    size_t e = r.find("\n```", s);
    r = r.substr(s + 1, e == string::npos ? string::npos : e - s - 1);
  } else r = trim(r);
  while (!r.empty() && (r.back() == '\n' || r.back() == '\r')) r.pop_back();
  while (!r.empty() && r[0] == '\n') r.erase(0, 1);
  if (trim(r).empty()) return "";
  size_t lead = original.find_first_not_of(" \t\n");
  if (lead == string::npos) return r;
  size_t tail = original.find_last_not_of(" \t\n") + 1;
  size_t first = original.rfind('\n', lead);
  first = first == string::npos ? 0 : first + 1;
  string want = original.substr(first, lead - first);
  string body = r.substr(0, r.find_last_not_of(" \t\n") + 1);
  string have = lead_ws(body, 0);
  if (want.size() > have.size() && want.compare(0, have.size(), have) == 0) {
    // The model dropped the section's indentation, so shift every line back.
    string pad = want.substr(have.size()), o = pad;
    for (size_t i = 0; i < body.size(); i++) {
      o += body[i];
      if (body[i] == '\n' && i + 1 < body.size() && body[i + 1] != '\n') o += pad;
    }
    body.swap(o);
  } else if (want.empty() && !have.empty() && body.find('\n') == string::npos) body.erase(0, have.size());
  return original.substr(0, first) + body + original.substr(tail);
}

string code_request(const string &text) {
  string t = trim(text), l = lower(t);
  if (t.size() > 400) return "";
  for (const char *p : {"please ", "can you ", "could you "})
    if (l.rfind(p, 0) == 0) t = trim(t.substr(string(p).size())), l = lower(t);
  while (!t.empty() && (t.back() == '.' || t.back() == '?')) t.pop_back(), l.pop_back();
  for (const char *s : {"open the code editor", "open code editor", "show the code editor", "code editor", "open the editor"})
    if (l == s) return ".";
  for (const char *s : {"edit the code in ", "edit code in ", "open in the code editor ", "open in the editor "}) {
    string k = s;
    if (l.rfind(k, 0) == 0) {
      string f = trim(t.substr(k.size()));
      if (!f.empty() && f.find(' ') == string::npos && (f.find('.') != string::npos || f.find('/') != string::npos)) return f;
    }
  }
  for (const char *e : {" in the code editor", " in the editor"}) {
    string k = e;
    if (l.size() > k.size() + 5 && l.rfind("open ", 0) == 0 && l.compare(l.size() - k.size(), k.size(), k) == 0) {
      string f = trim(t.substr(5, t.size() - 5 - k.size()));
      if (!f.empty() && f.find(' ') == string::npos) return f;
    }
  }
  return "";
}
