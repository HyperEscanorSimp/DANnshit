#include "custom.h"

#include "json.h"
#include "store.h"
#include "upload.h"
#include "web.h"

#include "gguf.h"

#include <algorithm>
#include <cctype>
#include <cstdio>
#include <filesystem>
#include <fstream>
#include <initializer_list>
#include <sstream>
#ifndef _WIN32
#include <cstdlib>
#include <unistd.h>
#endif

namespace fs = std::filesystem;
using std::string;
using json = common_json;

static const size_t kMaxSamples = 5000;

const std::vector<Candidate> &base_models() {
#define HF "https://huggingface.co/"
  static const std::vector<Candidate> v = {
      {"SmolLM2 360M", HF "bartowski/SmolLM2-360M-Instruct-GGUF/resolve/main/SmolLM2-360M-Instruct-Q8_0.gguf", nullptr, 386},
      {"Qwen2.5 0.5B", HF "Qwen/Qwen2.5-0.5B-Instruct-GGUF/resolve/main/qwen2.5-0.5b-instruct-q8_0.gguf", nullptr, 675},
      {"Qwen3 0.6B", HF "unsloth/Qwen3-0.6B-GGUF/resolve/main/Qwen3-0.6B-Q8_0.gguf", nullptr, 639},
      {"Llama 3.2 1B", HF "bartowski/Llama-3.2-1B-Instruct-GGUF/resolve/main/Llama-3.2-1B-Instruct-Q8_0.gguf", nullptr, 1321},
  };
  return v;
}

string untrainable(const string &model) {
  gguf_init_params p{true, nullptr};
  gguf_context *g = gguf_init_from_file(model.c_str(), p);
  if (!g) return base_name(model) + " is not a GGUF model.";
  int64_t k = gguf_find_key(g, "general.architecture");
  string arch = k >= 0 && gguf_get_kv_type(g, k) == GGUF_TYPE_STRING ? gguf_get_val_str(g, k) : "";
  bool split = gguf_find_key(g, "split.count") >= 0;
  gguf_free(g);
  if (split) return base_name(model) + " is split into several files, so it cannot be trained.";
  if (arch == "llama" || arch == "qwen2" || arch == "qwen3") return "";
  return base_name(model) + " (" + (arch.empty() ? "unknown" : arch) + ") cannot be fine-tuned. Pick one of the listed base models.";
}

// ---------- Dataset detection ----------

static string key_of(const string &k) {
  string o;
  for (unsigned char c : lower(k))
    if (std::isalnum(c)) o += (char)c;
  return o;
}

using Row = std::vector<std::pair<string, string>>;

static string field(const Row &r, std::initializer_list<const char *> names, string *used = nullptr) {
  for (const char *n : names)
    for (auto &f : r)
      if (f.first == n && !f.second.empty()) {
        if (used) *used = n;
        return f.second;
      }
  return "";
}

static void push(Dataset &d, Sample s) {
  s.system = trim(s.system), s.prompt = trim(s.prompt), s.answer = trim(s.answer);
  if (s.answer.empty() || d.samples.size() >= kMaxSamples) return;
  d.samples.push_back(std::move(s));
}

static void add_text(Dataset &d, const string &text) {
  // Split long text at paragraph or line breaks into pieces of about 1000 characters.
  string cur;
  std::istringstream in(text);
  for (string line; std::getline(in, line);) {
    while (line.size() > 1200) {
      size_t cut = line.rfind(". ", 1000);
      if (cut == string::npos || cut < 300) cut = line.rfind(' ', 1000);
      if (cut == string::npos || cut < 300) cut = 1000;
      if (!cur.empty()) push(d, {"", "", cur}), cur.clear();
      push(d, {"", "", line.substr(0, cut + 1)});
      line.erase(0, cut + 1);
    }
    if (cur.size() + line.size() > 1000 && !cur.empty()) push(d, {"", "", cur}), cur.clear();
    cur += line + "\n";
    if (trim(line).empty() && cur.size() > 400) push(d, {"", "", cur}), cur.clear();
  }
  if (!cur.empty()) push(d, {"", "", cur});
}

// Turns one record into samples and names the layout it used.
static string add_row(Dataset &d, const Row &r) {
  string sys = field(r, {"system", "systemprompt", "persona"});
  string qk, ak;
  string q = field(r, {"instruction", "prompt", "question", "query", "user", "human", "request", "q", "ask", "input", "source"}, &qk);
  string a = field(r, {"output", "response", "answer", "completion", "assistant", "reply", "answers", "target", "chosen", "a", "bot", "gpt", "label"}, &ak);
  if (!q.empty() && !a.empty()) {
    string extra = qk == "input" ? "" : field(r, {"input", "context"});
    if (!extra.empty()) q += "\n\n" + extra;
    push(d, {sys, q, a});
    return qk + "/" + ak + " pairs";
  }
  string t = field(r, {"text", "content", "body", "document", "passage", "paragraph", "article", "story", "description"});
  if (!t.empty()) {
    string title = field(r, {"title", "heading", "name"});
    add_text(d, title.empty() ? t : title + "\n" + t);
    return "text records";
  }
  if (r.size() == 2 && !r[0].second.empty() && !r[1].second.empty()) {
    push(d, {sys, r[0].second, r[1].second});
    return r[0].first + "/" + r[1].first + " pairs";
  }
  string all;
  for (auto &f : r)
    if (!f.second.empty()) all += f.first + ": " + f.second + "\n";
  if (all.empty()) return "";
  push(d, {"", "", all});
  return "records";
}

static string jtext(const json &j) {
  if (j.is_string()) return j.get<string>();
  if (j.is_null()) return "";
  if (j.is_array()) {
    string o;
    for (size_t i = 0; i < j.size(); i++) {
      string t = jtext(j[i]);
      if (!t.empty()) o += (o.empty() ? "" : "\n") + t;
    }
    return o;
  }
  if (j.is_object()) {
    for (const char *k : {"text", "content", "value", "answer"})
      if (j.contains(k)) return jtext(j.at(k));
    return "";
  }
  return j.dump_safe();
}

static string jget(const json &j, std::initializer_list<const char *> ks) {
  for (const char *k : ks)
    if (j.contains(k)) {
      string t = jtext(j.at(k));
      if (!t.empty()) return t;
    }
  return "";
}

static string add_json(Dataset &d, const json &j) {
  if (j.is_string()) {
    add_text(d, j.get<string>());
    return "text records";
  }
  if (!j.is_object()) return "";
  for (const char *k : {"messages", "conversations", "conversation", "turns", "chat", "dialog", "dialogue"}) {
    if (!j.contains(k) || !j.at(k).is_array()) continue;
    const json &m = j.at(k);
    string sys, q;
    bool any = false;
    for (size_t i = 0; i < m.size(); i++) {
      const json &t = m[i];
      string role, text;
      if (t.is_string()) role = i % 2 ? "assistant" : "user", text = t.get<string>();
      else if (t.is_object()) role = lower(jget(t, {"role", "from", "speaker", "author"})), text = jget(t, {"content", "value", "text", "message"});
      if (text.empty()) continue;
      if (role == "system") sys = text;
      else if (role == "user" || role == "human" || role == "prompter") q = text;
      else if ((role == "assistant" || role == "gpt" || role == "bot" || role == "model" || role == "chatgpt") && !q.empty()) {
        push(d, {sys, q, text});
        q.clear();
        any = true;
      }
    }
    if (any) return "chat conversations";
  }
  Row r;
  for (const auto &[k, v] : j.items()) r.push_back({key_of(k), jtext(v)});
  return add_row(d, r);
}

static std::vector<std::vector<string>> csv_rows(const string &s, char sep) {
  std::vector<std::vector<string>> rows;
  std::vector<string> row;
  string cell;
  bool quoted = false;
  for (size_t i = 0; i <= s.size() && rows.size() <= kMaxSamples; i++) {
    char c = i < s.size() ? s[i] : '\n';
    if (quoted) {
      if (c == '"' && i + 1 < s.size() && s[i + 1] == '"') cell += '"', i++;
      else if (c == '"') quoted = false;
      else if (i < s.size()) cell += c;
      continue;
    }
    if (c == '"' && cell.empty()) quoted = true;
    else if (c == sep) row.push_back(cell), cell.clear();
    else if (c == '\n') {
      row.push_back(cell), cell.clear();
      if (row.size() > 1 || !trim(row[0]).empty()) rows.push_back(row);
      row.clear();
    } else if (c != '\r') cell += c;
  }
  return rows;
}

// Finds a "Q:" or "User:" style label at the start of a line. 1 asks, 2 answers.
static int label_of(const string &line, string &rest) {
  string l = lower(trim(line));
  size_t c = l.find(':');
  if (c == string::npos || c > 12) return 0;
  string k = key_of(l.substr(0, c));
  int kind = 0;
  for (const char *x : {"q", "question", "user", "human", "prompt", "instruction", "input", "customer"})
    if (k == x) kind = 1;
  for (const char *x : {"a", "answer", "assistant", "ai", "bot", "response", "output", "reply", "agent"})
    if (k == x) kind = 2;
  if (kind) rest = trim(trim(line).substr(c + 1));
  return kind;
}

Dataset parse_dataset(const string &raw, const string &ext) {
  Dataset d;
  string text = raw;
  if (text.rfind("\xEF\xBB\xBF", 0) == 0) text.erase(0, 3);
  string t = trim(text);
  if (t.empty()) return d.error = "That dataset is empty.", d;
  auto done = [&](const string &kind, const string &layout) {
    d.format = kind + (layout.empty() ? "" : " with " + layout);
    if (d.samples.empty()) d.error = "No usable examples were found in that dataset.";
    return d;
  };
  if (t[0] == '[' || t[0] == '{') {
    json j = json::parse_no_throw(t);
    if (!j.is_discarded()) {
      const json *list = &j;
      if (j.is_object())
        for (const auto &[k, v] : j.items())
          if (v.is_array() && v.size() && k != "messages" && k != "conversations" && k != "conversation" && k != "turns" &&
              (v[0].is_object() || v[0].is_string())) {
            list = &v;
            break;
          }
      string layout;
      if (list->is_array()) {
        for (size_t i = 0; i < list->size() && d.samples.size() < kMaxSamples; i++) {
          string l = add_json(d, (*list)[i]);
          if (layout.empty()) layout = l;
        }
      } else if (j.is_object()) {
        // A plain mapping of questions to answers.
        bool map = j.size() > 1;
        for (const auto &[k, v] : j.items()) map &= v.is_string() && k.find(' ') != string::npos;
        if (map) {
          for (const auto &[k, v] : j.items()) push(d, {"", k, v.get<string>()});
          layout = "question/answer pairs";
        } else layout = add_json(d, j);
      }
      return done("JSON", layout);
    }
    if (t[0] == '{') {
      std::istringstream in(t);
      string layout;
      int good = 0, bad = 0;
      for (string line; std::getline(in, line) && d.samples.size() < kMaxSamples;) {
        if (trim(line).empty()) continue;
        json r = json::parse_no_throw(line);
        if (r.is_discarded()) {
          if (++bad > 3 && good == 0) break;
          continue;
        }
        good++;
        string l = add_json(d, r);
        if (layout.empty()) layout = l;
      }
      if (good > bad) return done("JSON Lines", layout);
      d.samples.clear();
    }
  }
  string first = t.substr(0, t.find('\n'));
  for (char sep : {'\t', ',', ';', '|'}) {
    bool hinted = ext == "csv" || ext == "tsv";
    size_t n = std::count(first.begin(), first.end(), sep);
    if (!n || (!hinted && sep != '\t' && n < 1)) continue;
    if (!hinted && sep != '\t') {
      // Only treat unlabeled text as a table when its header names known fields.
      string h = key_of(first);
      bool known = false;
      for (const char *k : {"question", "prompt", "instruction", "input", "answer", "response", "output"})
        known |= h.find(k) != string::npos;
      if (!known || first.size() > 200) continue;
    }
    auto rows = csv_rows(t, sep);
    if (rows.size() < 2 || rows[0].size() < 2) continue;
    size_t same = 0;
    for (auto &r : rows) same += r.size() == rows[0].size();
    if (same * 10 < rows.size() * 8) continue;
    string layout;
    bool header = true;
    if (sep == '\t' && !hinted && rows[0].size() == 2 && rows[0][0].size() > 20) header = false;
    for (size_t i = header ? 1 : 0; i < rows.size(); i++) {
      if (rows[i].size() != rows[0].size()) continue;
      Row r;
      for (size_t c = 0; c < rows[i].size(); c++)
        r.push_back({header ? key_of(rows[0][c]) : (c ? "answer" : "question"), trim(rows[i][c])});
      string l = add_row(d, r);
      if (layout.empty()) layout = l;
    }
    return done(sep == '\t' ? "TSV" : "CSV", layout);
  }
  // Labeled question and answer text.
  std::istringstream in(t);
  Sample cur;
  int state = 0;
  for (string line; std::getline(in, line);) {
    string rest;
    int k = label_of(line, rest);
    if (k == 1) {
      if (state == 2) push(d, cur);
      cur = Sample(), cur.prompt = rest, state = 1;
    } else if (k == 2 && state == 1) cur.answer = rest, state = 2;
    else if (state == 1) cur.prompt += "\n" + line;
    else if (state == 2) cur.answer += "\n" + line;
  }
  if (state == 2) push(d, cur);
  if (d.samples.size() >= 2) return done("Text", "question/answer pairs");
  d.samples.clear();
  add_text(d, t);
  return done("Plain text", "");
}

static string ext_of(const string &p) {
  string e = lower(fs::path(p).extension().string());
  return e.empty() ? e : e.substr(1);
}

// The readable text of a web page's body, one paragraph per block, without menus, headers, footers or sidebars.
static string body_text(const string &html) {
  string low = lower(html);
  auto tag_at = [&](size_t i, const string &tag) {
    if (low.compare(i, tag.size(), tag) != 0 || i + tag.size() >= low.size()) return false;
    char c = low[i + tag.size()];
    return c == '>' || c == '/' || std::isspace((unsigned char)c);
  };
  size_t i = 0, end = low.size();
  for (size_t at = low.find("<body"); at != string::npos; at = low.find("<body", at + 1))
    if (tag_at(at, "<body")) {
      i = at;
      size_t close = low.rfind("</body");
      if (close != string::npos && close > at) end = close;
      break;
    }
  string out, part;
  auto flush = [&] {
    string t = html_text(part);
    if (!t.empty()) out += t + "\n\n";
    part.clear();
  };
  while (i < end) {
    if (low[i] == '<') {
      bool skipped = false;
      for (const char *tag : {"script", "style", "nav", "header", "footer", "aside"})
        if (tag_at(i, string("<") + tag)) {
          size_t close = low.find(string("</") + tag, i);
          if (close != string::npos) close = low.find('>', close);
          i = close == string::npos ? end : close + 1;
          skipped = true;
          break;
        }
      if (skipped) continue;
      for (const char *tag : {"</p", "</div", "</li", "</h1", "</h2", "</h3", "</h4", "</blockquote", "<br"})
        if (tag_at(i, tag)) flush();
    }
    part += html[i++];
  }
  flush();
  return out;
}

static Dataset read_one(const string &path) {
  Dataset d;
  string e = ext_of(path), text, err;
  std::error_code ec;
  if (e == "parquet" || e == "arrow") return d.error = "Export the dataset as JSON Lines, CSV or text first.", d;
  bool html = e == "html" || e == "htm";
  bool plain = html || e == "json" || e == "jsonl" || e == "ndjson" || e == "csv" || e == "tsv" || e == "txt" || e == "md";
  if (plain) {
    auto size = fs::file_size(path, ec);
    if (ec) return d.error = "Could not open " + path + ".", d;
    if (size > (100u << 20)) return d.error = "That dataset is larger than 100 MB.", d;
    std::ifstream f(path, std::ios::binary);
    std::ostringstream o;
    o << f.rdbuf();
    text = o.str();
    if (text.find('\0') != string::npos) return d.error = base_name(path) + " is not a text file.", d;
    if (html) {
      text = body_text(text), e = "txt";
      if (text.empty()) return d.error = "No readable body text was found in " + base_name(path) + ".", d;
    }
  } else {
    // Training reads whole books; attaching one to a chat only needs the start.
    text = read_document(path, err, 4u << 20);
    if (text.empty()) return d.error = err, d;
  }
  return parse_dataset(text, e);
}

static Dataset read_raw(const string &path) {
  std::error_code ec;
  if (!fs::is_directory(path, ec)) {
    if (!file_exists(path)) {
      Dataset d;
      d.error = "No such file or folder: " + path;
      return d;
    }
    return read_one(path);
  }
  Dataset all;
  std::vector<string> files;
  for (fs::recursive_directory_iterator it(path, fs::directory_options::skip_permission_denied, ec), end; !ec && it != end; it.increment(ec)) {
    string n = it->path().filename().string();
    if (n.empty() || n[0] == '.' || n == "scrape-index" || n == ".scrape-index" || it->is_symlink(ec)) {
      if (it->is_directory(ec)) it.disable_recursion_pending();
      continue;
    }
    if (it.depth() > 3) it.disable_recursion_pending();
    string e = ext_of(n);
    for (const char *ok : {"txt", "md", "json", "jsonl", "ndjson", "csv", "tsv", "pdf", "docx", "odt", "html", "htm", "epub"})
      if (e == ok && it->is_regular_file(ec)) files.push_back(it->path().string());
  }
  std::sort(files.begin(), files.end());
  std::vector<string> kinds;
  int used = 0;
  for (auto &f : files) {
    if (all.samples.size() >= kMaxSamples) break;
    Dataset d = read_one(f);
    if (!d.error.empty()) continue;
    used++;
    if (std::find(kinds.begin(), kinds.end(), d.format) == kinds.end()) kinds.push_back(d.format);
    for (auto &s : d.samples) push(all, std::move(s));
  }
  if (all.samples.empty()) return all.error = "No readable dataset files were found in " + path + ".", all;
  all.format = "a folder of " + std::to_string(used) + " file(s): " + kinds[0] + (kinds.size() > 1 ? " and others" : "");
  return all;
}

Dataset read_dataset(const string &path) {
  Dataset d = read_raw(path);
  std::set<string> seen;
  for (auto &s : d.samples)
    for (const string *t : {&s.system, &s.prompt, &s.answer}) autocorrect(*t, {}, &seen);
  Spelling spelling;
  d.spellchecked = spell_suggest({seen.begin(), seen.end()}, spelling);
  for (auto &s : d.samples)
    for (string *t : {&s.system, &s.prompt, &s.answer}) *t = autocorrect(*t, spelling);
  return d;
}

// ---------- Autocorrect ----------

#ifndef _WIN32  // Windows has its own in windows/helpers.cpp
bool spell_suggest(const std::vector<string> &words, Spelling &out) {
  string path = (fs::temp_directory_path() / "dan-spell-XXXXXX").string();
  int fd = mkstemp(&path[0]);
  if (fd < 0) return false;
  close(fd);
  {
    std::ofstream f(path);
    for (auto &w : words) f << '^' << w << '\n';  // ^ keeps a word from being read as a command
  }
  bool found = false;
  for (const char *program : {"hunspell -a -i utf-8 -d en_US", "aspell -a --encoding=utf-8 -l en_US"}) {
    FILE *p = popen((string(program) + " < '" + path + "' 2>/dev/null").c_str(), "r");
    if (!p) continue;
    string reply;
    char buf[4096];
    for (size_t n; (n = fread(buf, 1, sizeof buf, p)) > 0;) reply.append(buf, n);
    if (pclose(p) != 0 || reply.empty()) continue;
    found = true;
    std::istringstream in(reply);
    // A misspelling reads "& word count offset: first, second".
    for (string line; std::getline(in, line);) {
      size_t colon = line.find(": ");
      if (line.compare(0, 2, "& ") != 0 || colon == string::npos) continue;
      auto &list = out[line.substr(2, line.find(' ', 2) - 2)];
      for (size_t at = colon + 2; at < line.size() && list.size() < 8;) {
        size_t end = line.find(", ", at);
        if (end == string::npos) end = line.size();
        list.push_back(line.substr(at, end - at));
        at = end + 2;
      }
    }
    break;
  }
  std::remove(path.c_str());
  return found;
}
#endif

// Edits between two words, counting swapped neighbours as one.
static size_t edits(const string &a, const string &b) {
  std::vector<std::vector<size_t>> d(a.size() + 1, std::vector<size_t>(b.size() + 1));
  for (size_t i = 0; i <= a.size(); i++) d[i][0] = i;
  for (size_t j = 0; j <= b.size(); j++) d[0][j] = j;
  for (size_t i = 1; i <= a.size(); i++)
    for (size_t j = 1; j <= b.size(); j++) {
      d[i][j] = std::min({d[i - 1][j] + 1, d[i][j - 1] + 1, d[i - 1][j - 1] + (a[i - 1] != b[j - 1])});
      if (i > 1 && j > 1 && a[i - 1] == b[j - 2] && a[i - 2] == b[j - 1]) d[i][j] = std::min(d[i][j], d[i - 2][j - 2] + 1);
    }
  return d[a.size()][b.size()];
}

// The suggestion close enough to `word` to apply without asking, or `word`.
// `strict` allows only a missing apostrophe or swapped letters, for words that may be names.
static string best_fix(const string &word, const std::vector<string> &suggestions, bool strict) {
  string l = lower(word);
  if (l.size() < 3 || suggestions.empty()) return word;
  auto without = [](string s, char c) {
    s.erase(std::remove(s.begin(), s.end(), c), s.end());
    return s;
  };
  string pick;
  for (auto &s : suggestions)
    if (pick.empty() && without(lower(s), '\'') == l) pick = s;
  if (pick.empty() && without(suggestions[0], ' ') == l) pick = suggestions[0];  // "alot"
  for (auto &s : suggestions) {
    string sorted_s = lower(s), sorted_w = l;
    std::sort(sorted_s.begin(), sorted_s.end()), std::sort(sorted_w.begin(), sorted_w.end());
    if (pick.empty() && sorted_s == sorted_w && edits(l, lower(s)) == 1) pick = s;
  }
  // Short words have too many near neighbours to guess between ("wich": winch or which?).
  for (auto &s : suggestions)
    if (!strict && pick.empty() && l.size() > 4 && s.find_first_of(" -") == string::npos && edits(l, lower(s)) <= (l.size() > 7 ? 2u : 1u))
      pick = s;
  if (pick.empty()) return word;
  if (std::isupper((unsigned char)word[0])) pick[0] = (char)std::toupper((unsigned char)pick[0]);
  return pick;
}

string autocorrect(const string &text, const Spelling &spelling, std::set<string> *seen) {
  for (const char *code : {"```", "\t", "\n    ", "{", "();", "</", "#include", "def ", "://www."})
    if (text.find(code) != string::npos) return text;
  string out, gap;
  bool start = true;  // the next word begins a sentence
  for (size_t i = 0; i < text.size();) {
    if (text[i] == ' ' || text[i] == '\n' || text[i] == '\r') {
      gap += text[i++];
      continue;
    }
    size_t e = text.find_first_of(" \r\n", i);
    if (e == string::npos) e = text.size();
    string chunk = text.substr(i, e - i);
    i = e;
    if (std::count(gap.begin(), gap.end(), '\n') > 1) start = true;
    if (!out.empty()) {
      bool punct = chunk.find_first_not_of(",.;!?") == string::npos;
      if (gap.find('\n') != string::npos) out += gap;
      else if (!punct) out += ' ';
    }
    gap.clear();

    size_t a = 0, b = chunk.size();
    while (a < b && std::ispunct((unsigned char)chunk[a])) a++;
    while (b > a && std::ispunct((unsigned char)chunk[b - 1])) b--;
    string word = chunk.substr(a, b - a);
    // Links, paths, file names, numbers and names such as iPhone stay as written.
    bool plain = !word.empty() && std::all_of(word.begin(), word.end(), [](unsigned char c) { return std::isalpha(c) || c == '\''; });
    bool inner_capital = plain && std::any_of(word.begin() + 1, word.end(), [](unsigned char c) { return std::isupper(c); });
    bool label = word == "i" && b < chunk.size() && (chunk[b] == ')' || chunk[b] == '.');
    if (plain && !inner_capital && !label && chunk.find_first_of("/\\@_`=<>") == string::npos) {
      bool capital = std::isupper((unsigned char)word[0]) != 0;
      // A capital in mid-sentence marks a name.
      if (!capital || start) {
        if (seen) seen->insert(word);
        auto found = spelling.find(word);
        if (found != spelling.end()) word = best_fix(word, found->second, capital);
      }
      if (word == "im") word = "I'm";
      if (word == "i" || word.compare(0, 2, "i'") == 0 || (start && a == 0)) word[0] = (char)std::toupper((unsigned char)word[0]);
      chunk = chunk.substr(0, a) + word + chunk.substr(b);
    }
    out += chunk;

    string l = lower(chunk);
    bool abbreviation = l == "etc." || l == "vs." || l == "mr." || l == "mrs." || l == "dr." || l.find('.') + 1 < l.size();
    char last = chunk.back();
    start = (last == '!' || last == '?' || (last == '.' && !abbreviation));
  }
  return out;
}

// ---------- Storage ----------

string custom_name(const string &text) {
  string o;
  for (unsigned char c : lower(trim(text))) {
    if (std::isalnum(c) || c == '_') o += (char)c;
    else if ((c == ' ' || c == '-') && !o.empty() && o.back() != '-') o += '-';
  }
  while (!o.empty() && o.back() == '-') o.pop_back();
  return o.substr(0, 40);
}

string dataset_repo(const string &text) {
  string s = trim(text);
  static const string start = "https://huggingface.co/datasets/";
  if (lower(s).rfind(start, 0) == 0) return hf_repo_id(s.substr(start.size()));
  return lower(s).rfind("https://", 0) != 0 && hf_repo_id(s) == s ? s : "";
}

string training_gguf(const std::vector<RepoFile> &files) {
  string best;
  int best_rank = 0;
  int64_t best_size = 0;
  for (auto &f : files) {
    string n = lower(f.path);
    if (n.find("mmproj") != string::npos || n.find("-of-0") != string::npos) continue;
    int rank = 6;
    const char *const order[] = {"q8_0", "f16", "q6_k", "q5_k", "q4_k"};  // f16 also matches bf16
    for (int i = 0; i < 5; i++)
      if (n.find(order[i]) != string::npos) {
        rank = i;
        break;
      }
    if (best.empty() || rank < best_rank || (rank == best_rank && f.size < best_size)) best = f.path, best_rank = rank, best_size = f.size;
  }
  return best;
}

string data_file(const std::vector<RepoFile> &files) {
  string best;
  int best_rank = 0;
  for (auto &f : files) {
    string n = lower(f.path), base = n.substr(n.find_last_of('/') + 1), e = base.substr(base.find_last_of('.') + 1);
    if (f.size > 100000000 || base == "readme.md" || base.find("dataset_info") == 0 || base == "state.json" ||
        base == "requirements.txt" || base == "license.txt" || base == "license.md" || base[0] == '.')
      continue;
    int rank = -1;
    if (e == "jsonl" || e == "ndjson" || e == "json" || e == "csv" || e == "tsv") rank = 0;
    else if (e == "txt" || e == "md" || e == "pdf" || e == "docx" || e == "odt" || e == "html" || e == "htm") rank = 3;
    if (rank < 0) continue;
    if (n.find("train") == string::npos)
      rank += n.find("test") != string::npos || n.find("valid") != string::npos || n.find("eval") != string::npos ? 2 : 1;
    if (best.empty() || rank < best_rank) best = f.path, best_rank = rank;
  }
  return best;
}

string dataset_link(const string &link, string &file) {
  static const string start = "https://huggingface.co/datasets/";
  if (link.compare(0, start.size(), start) != 0) return "";
  string url = link.substr(0, link.find_first_of("?#"));
  size_t blob = url.find("/blob/");
  if (blob != string::npos) url.replace(blob, 6, "/resolve/");
  if (url.find("/resolve/") == string::npos) return "";
  string e = lower(url.substr(url.find_last_of('.') + 1));
  bool readable = false;
  for (const char *ok : {"txt", "md", "json", "jsonl", "ndjson", "csv", "tsv", "pdf", "docx", "odt", "html", "htm"}) readable |= e == ok;
  if (!readable) return "";
  file = url.substr(start.size());
  for (char &c : file)
    if (!std::isalnum((unsigned char)c) && c != '.' && c != '_' && c != '-') c = '-';
  return url;
}

static string slurp(const string &p) {
  std::ifstream f(p, std::ios::binary);
  std::ostringstream o;
  o << f.rdbuf();
  return o.str();
}

std::vector<Sample> load_samples(const string &file) {
  std::vector<Sample> v;
  std::ifstream f(file);
  for (string line; std::getline(f, line);) {
    json j = json::parse_no_throw(line);
    if (!j.is_object()) continue;
    v.push_back({j.value("system", ""), j.value("prompt", ""), j.value("answer", "")});
  }
  return v;
}

bool CustomAIs::get(const string &name, CustomAI &c) const {
  if (name.empty() || custom_name(name) != name) return false;
  json j = json::parse_no_throw(slurp(path(name) + "/info.json"));
  if (!j.is_object()) return false;
  c.name = name;
  c.base = j.value("base", ""), c.model = j.value("model", "");
  c.sources = j.value("sources", ""), c.result = j.value("result", "");
  c.samples = j.value("samples", 0);
  if (!c.model.empty() && !file_exists(c.model)) c.model.clear(), c.result.clear();
  return true;
}

std::vector<CustomAI> CustomAIs::list() const {
  std::vector<CustomAI> v;
  std::error_code ec;
  for (fs::directory_iterator it(dir, ec), end; !ec && it != end; it.increment(ec)) {
    CustomAI c;
    if (get(it->path().filename().string(), c)) v.push_back(c);
  }
  std::sort(v.begin(), v.end(), [](const CustomAI &a, const CustomAI &b) { return a.name < b.name; });
  return v;
}

void CustomAIs::save(const CustomAI &c) const {
  std::error_code ec;
  fs::create_directories(path(c.name), ec);
  json j = json::object({{"base", c.base}, {"model", c.model}, {"sources", c.sources}, {"result", c.result}, {"samples", c.samples}});
  string p = path(c.name) + "/info.json";
  std::ofstream(p + ".tmp") << j.dump_safe(1) << "\n";
  fs::rename(p + ".tmp", p, ec);
}

bool CustomAIs::remove(const string &name) const {
  CustomAI c;
  if (!get(name, c)) return false;
  std::error_code ec;
  fs::remove_all(path(name), ec);
  return !ec;
}

bool CustomAIs::add(const string &name, const std::vector<Sample> &s) const {
  std::ofstream f(path(name) + "/dataset.jsonl", std::ios::app);
  for (auto &x : s) f << json::object({{"system", x.system}, {"prompt", x.prompt}, {"answer", x.answer}}).dump_safe() << "\n";
  return (bool)f;
}

void CustomAIs::clear(const string &name) const {
  std::error_code ec;
  fs::remove(path(name) + "/dataset.jsonl", ec);
}

int CustomAIs::rate(const string &name, const Sample &s, bool keep) const {
  std::vector<Sample> all = load_samples(path(name) + "/dataset.jsonl");
  all.erase(std::remove_if(all.begin(), all.end(), [&](const Sample &x) { return x.prompt == s.prompt && x.answer == s.answer; }), all.end());
  if (keep) all.push_back(s);
  clear(name);
  return add(name, all) ? (int)all.size() : -1;
}

// ---------- Plain text ----------

string custom_request(const string &text) {
  string t = trim(text);
  if (t.empty() || t.size() > 500 || t.find('\n') != string::npos) return "";
  while (!t.empty() && (t.back() == '.' || t.back() == '!' || t.back() == '?')) t.pop_back();
  for (const char *p : {"please ", "can you ", "could you ", "dan, ", "i want to ", "i'd like to ", "let's "})
    if (lower(t).rfind(p, 0) == 0) t = trim(t.substr(string(p).size()));
  string l = lower(t);
  auto after = [&](std::initializer_list<const char *> starts, string &rest) {
    for (const char *s : starts) {
      size_t n = string(s).size();
      if (l.compare(0, n, s) == 0) return rest = trim(t.substr(n)), true;
    }
    return false;
  };
  // Splits "name with rest" at the first of the given words.
  auto split = [](const string &s, std::initializer_list<const char *> words, string &a, string &b) {
    string ls = " " + lower(s);
    size_t best = string::npos, len = 0;
    for (const char *w : words) {
      size_t at = ls.find(w);
      if (at < best) best = at, len = string(w).size();
    }
    if (best == string::npos) return a = s, b = "", false;
    a = trim(s.substr(0, best ? best - 1 : 0));
    b = trim(s.substr(best - 1 + len));
    return true;
  };
  auto unquote = [](string s) {
    while (!s.empty() && (s.front() == '"' || s.front() == '\'')) s.erase(0, 1);
    while (!s.empty() && (s.back() == '"' || s.back() == '\'')) s.pop_back();
    return s;
  };
  string r, a, b;
  for (const char *s : {"list custom ais", "list my custom ais", "show custom ais", "show my custom ais", "what custom ais do i have", "my custom ais"})
    if (l == s) return "list";
  if (after({"create a custom ai", "create a new custom ai", "make a custom ai", "make a new custom ai", "build a custom ai",
             "new custom ai", "create a custom model", "make a custom model", "create my own ai", "make my own ai"}, r)) {
    string lr = lower(r);
    for (const char *p : {"model ", "called ", "named "})
      if (lr.rfind(p, 0) == 0) r = trim(r.substr(string(p).size())), lr = lower(r);
    if (lr == "model") r.clear();
    split(r, {" using ", " with ", " based on ", " from ", " on "}, a, b);
    string lb = lower(b);
    for (const char *p : {"the base model ", "base model ", "the "})
      if (lb.rfind(p, 0) == 0) b = trim(b.substr(string(p).size())), lb = lower(b);
    for (const char *p : {" as the base model", " as a base model", " as the base", " as base"})
      if (lb.size() > string(p).size() && lb.compare(lb.size() - string(p).size(), string::npos, p) == 0) b.resize(b.size() - string(p).size());
    return "new " + custom_name(unquote(a)) + (b.empty() ? "" : " " + b);
  }
  if (after({"train my custom ai ", "train the custom ai ", "train custom ai ", "retrain my custom ai ", "retrain the custom ai ",
             "retrain custom ai ", "fine-tune my custom ai ", "fine-tune the custom ai ", "fine-tune custom ai ", "finetune custom ai "}, r))
    return "train " + custom_name(unquote(r));
  if (after({"use my custom ai ", "use the custom ai ", "use custom ai ", "switch to my custom ai ", "switch to the custom ai ",
             "switch to custom ai ", "load my custom ai ", "load the custom ai ", "load custom ai "}, r))
    return "use " + custom_name(unquote(r));
  if (after({"delete my custom ai ", "delete the custom ai ", "delete custom ai ", "remove my custom ai ", "remove the custom ai ",
             "remove custom ai "}, r))
    return "delete " + custom_name(unquote(r));
  if (after({"add the dataset ", "add a dataset ", "add dataset ", "add my dataset ", "use the dataset ", "load the dataset "}, r)) {
    string lr = lower(r);
    if (lr.rfind("from ", 0) == 0 || lr.rfind("at ", 0) == 0) r = trim(r.substr(r.find(' ') + 1));
    string path = r, who;
    size_t to = lower(r).rfind(" to ");
    if (to != string::npos) {
      who = trim(r.substr(to + 4)), path = trim(r.substr(0, to));
      string lw = lower(who);
      for (const char *p : {"my custom ai ", "the custom ai ", "custom ai ", "my ", "the "})
        if (lw.rfind(p, 0) == 0) {
          who = trim(who.substr(string(p).size()));
          break;
        }
    }
    path = unquote(path);
#ifdef _WIN32
    path = dan_user_path(path);
#endif
    if (path.empty() || (path[0] != '/' && path.rfind("~/", 0) != 0 && path.rfind("./", 0) != 0)) return "";
    return "data " + (who.empty() ? string(".") : custom_name(unquote(who))) + " " + path;
  }
  return "";
}
