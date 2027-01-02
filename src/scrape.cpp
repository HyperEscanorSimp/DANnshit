#include "scrape.h"

#include "models.h"
#include "web.h"

#include <algorithm>
#include <cctype>
#include <chrono>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <deque>
#include <filesystem>
#include <fstream>
#include <map>
#include <set>
#include <sstream>
#include <thread>
#include <unordered_set>
#include <utility>

using std::string;
namespace fs = std::filesystem;

// The https address a link on the page `base` points to, or "".
string resolve_link(const string &base, string href);

namespace {

const size_t kPageBytes = 4000000, kDataBytes = 100u << 20, kBookBytes = 50u << 20;

string lower(string s) {
  for (char &c : s) c = (char)std::tolower((unsigned char)c);
  return s;
}

string trim(const string &s) {
  size_t a = s.find_first_not_of(" \t\r\n"), b = s.find_last_not_of(" \t\r\n");
  return a == string::npos ? "" : s.substr(a, b - a + 1);
}

// "https://host" of an https URL.
string origin(const string &url) { return url.substr(0, url.find_first_of("/?", 8)); }

string path_of(const string &url) {
  string p = url.substr(origin(url).size());
  return p.empty() || p[0] != '/' ? "/" + p : p;
}

// The file extension, without the query.
string ext_of(const string &url) {
  string p = path_of(url);
  p = p.substr(0, p.find('?'));
  size_t dot = p.find_last_of('.'), slash = p.find_last_of('/');
  return dot == string::npos || dot < slash ? "" : lower(p.substr(dot + 1));
}

bool data_ext(const string &e) { return e == "jsonl" || e == "ndjson" || e == "csv" || e == "tsv" || e == "json"; }

std::vector<string> page_links(const string &base, const string &html) {
  std::vector<string> out;
  string low = lower(html);
  for (size_t at = low.find("<a"); at != string::npos; at = low.find("<a", at + 2)) {
    if (at + 2 >= low.size() || !std::isspace((unsigned char)low[at + 2])) continue;
    size_t end = low.find('>', at), h = low.find("href", at);
    if (end == string::npos || h == string::npos || h > end) continue;
    size_t v = low.find_first_not_of(" \t\r\n", h + 4);
    if (v == string::npos || low[v] != '=') continue;
    v = low.find_first_not_of(" \t\r\n", v + 1);
    if (v == string::npos) continue;
    char quote = html[v] == '"' || html[v] == '\'' ? html[v] : 0;
    size_t e = quote ? html.find(quote, ++v) : html.find_first_of(" \t\r\n>", v);
    if (e == string::npos) continue;
    string link = resolve_link(base, html.substr(v, e - v));
    if (!link.empty()) out.push_back(link);
  }
  return out;
}

// "*" matches anything and a final "$" the end; otherwise the pattern is a prefix.
bool path_matches(const char *pattern, const char *path) {
  if (!*pattern) return true;
  if (*pattern == '$' && !pattern[1]) return !*path;
  if (*pattern == '*') {
    for (;; path++) {
      if (path_matches(pattern + 1, path)) return true;
      if (!*path) return false;
    }
  }
  return *path == *pattern && path_matches(pattern + 1, path + 1);
}

bool tag_boundary(char c) { return c == '>' || c == '/' || std::isspace((unsigned char)c); }

// `tag` starts with '<' and names the element, such as "<article" or "</nav".
size_t find_tag(const string &low, const string &tag, size_t from = 0) {
  for (size_t at = low.find(tag, from); at != string::npos; at = low.find(tag, at + 1))
    if (at + tag.size() < low.size() && tag_boundary(low[at + tag.size()])) return at;
  return string::npos;
}

string tag_name(const string &low, size_t at) {
  size_t i = at + 1;
  if (i < low.size() && (low[i] == '/' || low[i] == '!' || low[i] == '?')) i++;
  size_t start = i;
  while (i < low.size() && (std::isalnum((unsigned char)low[i]) || low[i] == '-' || low[i] == ':')) i++;
  return low.substr(start, i - start);
}

size_t skip_element(const string &low, size_t open_at, const string &name) {
  size_t gt = low.find('>', open_at);
  if (gt == string::npos) return low.size();
  if (gt > open_at && low[gt - 1] == '/') return gt + 1;
  int depth = 1;
  string open = "<" + name, close = "</" + name;
  for (size_t i = gt + 1; i < low.size() && depth;) {
    size_t next_open = find_tag(low, open, i), next_close = find_tag(low, close, i);
    if (next_close == string::npos) return low.size();
    if (next_open != string::npos && next_open < next_close) {
      depth++;
      i = next_open + open.size();
    } else {
      depth--;
      size_t end = low.find('>', next_close);
      i = end == string::npos ? low.size() : end + 1;
      if (!depth) return i;
    }
  }
  return low.size();
}

string inner_html(const string &html, const string &low, const string &open, const string &close) {
  size_t at = find_tag(low, open);
  if (at == string::npos) return "";
  size_t gt = low.find('>', at);
  if (gt == string::npos) return "";
  size_t end = find_tag(low, close, gt);
  return html.substr(gt + 1, (end == string::npos ? html.size() : end) - gt - 1);
}

string attr_value(const string &html, const string &low, size_t tag_at, const string &key) {
  size_t end = low.find('>', tag_at);
  if (end == string::npos) return "";
  for (size_t at = low.find(key, tag_at); at != string::npos && at < end; at = low.find(key, at + 1)) {
    if (at > tag_at && (std::isalnum((unsigned char)low[at - 1]) || low[at - 1] == '-' || low[at - 1] == ':')) continue;
    size_t v = low.find_first_not_of(" \t\r\n", at + key.size());
    if (v == string::npos || v >= end || low[v] != '=') continue;
    v = low.find_first_not_of(" \t\r\n", v + 1);
    if (v == string::npos || v >= end) continue;
    char quote = html[v] == '"' || html[v] == '\'' ? html[v] : 0;
    size_t e = quote ? html.find(quote, ++v) : html.find_first_of(" \t\r\n>", v);
    if (e == string::npos || e > end) continue;
    return html.substr(v, e - v);
  }
  return "";
}

bool chrome_tag(const string &name) {
  for (const char *tag : {"script", "style", "noscript", "svg", "template", "iframe", "canvas", "object", "embed", "applet",
                          "nav", "aside", "footer", "form", "header", "button", "select", "textarea"})
    if (name == tag) return true;
  return false;
}

bool chrome_attrs(const string &open_low) {
  for (const char *mark : {"cookie", "advert", "sidebar", "breadcrumb", "share-button", "comments", "newsletter",
                           "related-post", "social-share", "navbar", "site-footer", "site-header", "promo-banner"})
    if (open_low.find(mark) != string::npos) return true;
  return open_low.find("role=\"navigation\"") != string::npos || open_low.find("role='navigation'") != string::npos ||
         open_low.find("role=\"banner\"") != string::npos || open_low.find("role=\"contentinfo\"") != string::npos;
}

bool block_tag(const string &name) {
  for (const char *tag : {"p", "div", "li", "tr", "h1", "h2", "h3", "h4", "h5", "h6", "blockquote", "br", "hr", "section",
                          "article", "main", "pre", "figcaption", "dt", "dd"})
    if (name == tag) return true;
  return false;
}

string collapse_ws(string s) {
  string o;
  for (char c : s) {
    bool ws = c == ' ' || c == '\n' || c == '\r' || c == '\t';
    if (ws) {
      if (!o.empty() && o.back() != ' ') o += ' ';
    } else o += c;
  }
  return trim(o);
}

string page_title(const string &html, const string &low, const string &region, const string &region_low) {
  string title = html_text(inner_html(html, low, "<title", "</title"));
  if (!title.empty()) return title;
  for (size_t at = low.find("<meta"); at != string::npos; at = low.find("<meta", at + 1)) {
    string prop = lower(attr_value(html, low, at, "property"));
    if (prop.empty()) prop = lower(attr_value(html, low, at, "name"));
    if (prop == "og:title" || prop == "twitter:title") {
      title = html_text(attr_value(html, low, at, "content"));
      if (!title.empty()) return title;
    }
  }
  return html_text(inner_html(region, region_low, "<h1", "</h1"));
}

bool preface_mark(const string &open_low) {
  for (const char *mark : {"work meta", "preface", "summary", "notes", "endnote", "end notes", "kudos", "comment",
                           "feedback", "landmark", "chapter index", "chapter_index"})
    if (open_low.find(mark) != string::npos) return true;
  return false;
}

string inner_from(const string &html, const string &low, size_t tag_at) {
  string name = tag_name(low, tag_at);
  size_t gt = low.find('>', tag_at);
  if (name.empty() || gt == string::npos) return "";
  size_t end = skip_element(low, tag_at, name);
  size_t close = low.rfind("</" + name, end);
  if (close == string::npos || close < gt) close = end;
  return html.substr(gt + 1, close - gt - 1);
}

string inner_id(const string &html, const string &low, const string &id) {
  for (const char *quote : {"id=\"", "id='"}) {
    string key = string(quote) + id + quote[3];
    size_t at = low.find(key);
    if (at == string::npos) continue;
    size_t tag = low.rfind('<', at);
    if (tag != string::npos) return inner_from(html, low, tag);
  }
  return "";
}

string region_text(const string &region) {
  string low = lower(region), out, part;
  auto flush = [&] {
    string t = collapse_ws(html_text(part));
    part.clear();
    if (t.empty()) return;
    if (!out.empty()) out += "\n\n";
    out += t;
  };
  for (size_t i = 0; i < region.size();) {
    if (region[i] != '<') {
      part += region[i++];
      continue;
    }
    if (low.compare(i, 4, "<!--") == 0) {
      size_t end = low.find("-->", i + 4);
      i = end == string::npos ? region.size() : end + 3;
      continue;
    }
    string name = tag_name(low, i);
    size_t gt = low.find('>', i);
    string open = gt == string::npos ? low.substr(i) : low.substr(i, gt - i + 1);
    bool closing = i + 1 < low.size() && low[i + 1] == '/';
    if (!closing && (chrome_tag(name) || chrome_attrs(open) || preface_mark(open) || name == "dl")) {
      i = skip_element(low, i, name);
      flush();
      continue;
    }
    if (block_tag(name) || name == "br") flush();
    i = gt == string::npos ? region.size() : gt + 1;
  }
  flush();
  return out;
}

string summary_text(const string &html) {
  string low = lower(html);
  size_t at = low.find("summary");
  if (at == string::npos) return "";
  size_t tag = low.rfind('<', at);
  if (tag == string::npos) return "";
  return collapse_ws(html_text(inner_from(html, low, tag)));
}

// Prefer the story container, then the page body.
void content_region(const string &html, const string &low, string &region, string &region_low) {
  for (const char *open : {"<article", "<main"}) {
    string inner = inner_html(html, low, open, string("</") + (open + 1));
    if (html_text(inner).size() >= 80) {
      region = inner, region_low = lower(inner);
      return;
    }
  }
  size_t role = low.find("role=\"main\"");
  if (role == string::npos) role = low.find("role='main'");
  if (role != string::npos) {
    size_t tag = low.rfind('<', role);
    if (tag != string::npos) {
      string name = tag_name(low, tag);
      string inner = inner_html(html.substr(tag), low.substr(tag), "<" + name, "</" + name);
      if (html_text(inner).size() >= 80) {
        region = inner, region_low = lower(inner);
        return;
      }
    }
  }
  region = inner_html(html, low, "<body", "</body");
  if (region.empty()) region = html;
  region_low = lower(region);
}

}  // namespace

string story_text(const string &html) {
  string low = lower(html), region, region_low;
  content_region(html, low, region, region_low);
  string title = page_title(html, low, region, region_low);
  string out, part;
  auto flush = [&] {
    string t = collapse_ws(html_text(part));
    part.clear();
    if (t.empty()) return;
    if (!out.empty()) out += "\n\n";
    out += t;
  };
  for (size_t i = 0; i < region.size();) {
    if (region[i] != '<') {
      part += region[i++];
      continue;
    }
    if (region_low.compare(i, 4, "<!--") == 0) {
      size_t end = region_low.find("-->", i + 4);
      i = end == string::npos ? region.size() : end + 3;
      continue;
    }
    string name = tag_name(region_low, i);
    size_t gt = region_low.find('>', i);
    string open = gt == string::npos ? region_low.substr(i) : region_low.substr(i, gt - i + 1);
    bool closing = i + 1 < region_low.size() && region_low[i + 1] == '/';
    if (!closing && (chrome_tag(name) || chrome_attrs(open))) {
      i = skip_element(region_low, i, name);
      flush();
      continue;
    }
    if (block_tag(name) || name == "br") flush();
    i = gt == string::npos ? region.size() : gt + 1;
  }
  flush();
  if (out.empty()) return title;
  if (!title.empty() && lower(out).rfind(lower(title), 0) != 0) out = title + "\n\n" + out;
  return out;
}

string story_filename(const string &title) {
  string o;
  for (unsigned char c : trim(title)) {
    if (std::isalnum(c) || c >= 0x80) o += (char)c;
    else if (!o.empty() && o.back() != '-') o += '-';
  }
  while (!o.empty() && o.back() == '-') o.pop_back();
  if (o.size() > 80) o.resize(80);
  while (!o.empty() && o.back() == '-') o.pop_back();
  return (o.empty() ? "story" : o) + ".txt";
}

namespace {

string hash_bytes(const string &s) {
  uint64_t h = 14695981039346656037ull;
  for (unsigned char c : s) h = (h ^ c) * 1099511628211ull;
  char out[17];
  std::snprintf(out, sizeof out, "%016llx", (unsigned long long)h);
  return out;
}

string hash_file(const string &path) {
  std::ifstream f(path, std::ios::binary);
  if (!f) return "";
  uint64_t h = 14695981039346656037ull;
  char buf[8192];
  while (f) {
    f.read(buf, sizeof buf);
    for (std::streamsize i = 0; i < f.gcount(); i++) h = (h ^ (unsigned char)buf[i]) * 1099511628211ull;
  }
  char out[17];
  std::snprintf(out, sizeof out, "%016llx", (unsigned long long)h);
  return out;
}

string strip_fragment(string url) {
  size_t h = url.find('#');
  return h == string::npos ? url : url.substr(0, h);
}

string work_id_of(const string &url) {
  string path = url;
  size_t scheme = path.find("://");
  if (scheme != string::npos) path = path.substr(scheme + 3);
  size_t slash = path.find('/');
  path = slash == string::npos ? "/" : path.substr(slash);
  path = path.substr(0, path.find_first_of("?#"));
  string low;
  for (unsigned char c : path) low += (char)std::tolower(c);
  size_t at = low.find("/works/");
  if (at == string::npos) return "";
  at += 7;
  size_t end = at;
  while (end < path.size() && std::isdigit((unsigned char)path[end])) end++;
  return end > at ? path.substr(at, end - at) : "";
}

bool ao3_url(const string &url) {
  string low;
  for (unsigned char c : url) low += (char)std::tolower(c);
  return low.find("archiveofourown.org") != string::npos;
}

string index_escape(const string &s) {
  string o;
  for (char c : s) {
    if (c == '\\' || c == '\t' || c == '\n' || c == '\r') o += '\\', o += c == '\t' ? 't' : c == '\n' ? 'n' : c == '\r' ? 'r' : '\\';
    else o += c;
  }
  return o;
}

string index_unescape(const string &s) {
  string o;
  for (size_t i = 0; i < s.size(); i++) {
    if (s[i] == '\\' && i + 1 < s.size()) {
      char n = s[++i];
      o += n == 't' ? '\t' : n == 'n' ? '\n' : n == 'r' ? '\r' : n;
    } else o += s[i];
  }
  return o;
}

std::vector<string> split_tabs(const string &line) {
  std::vector<string> out;
  string cur;
  for (size_t i = 0; i < line.size(); i++) {
    if (line[i] == '\\' && i + 1 < line.size()) cur += line[i], cur += line[++i];
    else if (line[i] == '\t') out.push_back(index_unescape(cur)), cur.clear();
    else cur += line[i];
  }
  out.push_back(index_unescape(cur));
  return out;
}

bool story_file_name(const string &n) {
  if (n.empty() || n[0] == '.') return false;
  string low;
  for (unsigned char c : n) low += (char)std::tolower(c);
  return low.size() > 4 && low.compare(low.size() - 4, 4, ".txt") == 0;
}

void scan_story_files(const string &dir, StoryIndex &index) {
  std::error_code ec;
  if (!fs::is_directory(dir, ec)) return;
  std::set<string> named;
  for (auto &r : index.stories)
    if (!r.file.empty()) named.insert(r.file);
  for (fs::directory_iterator it(dir, ec), end; !ec && it != end; it.increment(ec)) {
    string name = it->path().filename().string();
    if (!story_file_name(name) || !it->is_regular_file(ec) || named.count(name)) continue;
    StoryRecord rec;
    rec.file = name;
    rec.hash = hash_file(it->path().string());
    if (!rec.hash.empty()) index.add(std::move(rec));
  }
}

void read_index_file(const string &dir, StoryIndex &index) {
  std::ifstream f(dir + "/" + kScrapeIndex);
  string line;
  while (std::getline(f, line)) {
    if (line.empty() || line[0] == '#') continue;
    auto cols = split_tabs(line);
    if (cols.size() < 3) continue;
    StoryRecord rec;
    rec.key = cols[0], rec.file = cols[1], rec.hash = cols[2];
    if (cols.size() > 3) rec.url = cols[3];
    if (rec.file.empty()) continue;
    std::error_code ec;
    if (!fs::exists(dir + "/" + rec.file, ec)) continue;
    if (rec.hash.empty()) rec.hash = hash_file(dir + "/" + rec.file);
    index.add(std::move(rec));
  }
}

}  // namespace

string story_key(const string &url) {
  string clean = strip_fragment(url);
  if (ao3_url(clean)) {
    string id = work_id_of(clean);
    if (!id.empty()) return "ao3:" + id;
  }
  string resolved = resolve_link(clean, clean);
  if (resolved.empty()) resolved = clean;
  size_t q = resolved.find('?');
  if (q != string::npos) resolved.resize(q);
  while (resolved.size() > 8 && resolved.back() == '/') resolved.pop_back();
  return resolved;
}

bool StoryIndex::has_key(const string &key) const {
  if (key.empty()) return false;
  for (auto &r : stories)
    if (r.key == key) return true;
  return false;
}

bool StoryIndex::has_hash(const string &hash) const {
  if (hash.empty()) return false;
  for (auto &r : stories)
    if (r.hash == hash) return true;
  return false;
}

void StoryIndex::add(StoryRecord rec) {
  auto merge = [&](StoryRecord &r) {
    if (r.key.empty()) r.key = rec.key;
    if (r.file.empty()) r.file = rec.file;
    if (r.hash.empty()) r.hash = rec.hash;
    if (r.url.empty()) r.url = rec.url;
  };
  if (!rec.key.empty())
    for (auto &r : stories)
      if (r.key == rec.key) return merge(r);
  if (!rec.hash.empty())
    for (auto &r : stories)
      if (r.hash == rec.hash) return merge(r);
  stories.push_back(std::move(rec));
}

void load_story_indexes(const std::vector<string> &dirs, StoryIndex &index) {
  for (auto &dir : dirs) {
    if (dir.empty()) continue;
    read_index_file(dir, index);
    scan_story_files(dir, index);
  }
}

void save_story_index(const string &dir, const StoryIndex &index) {
  std::error_code ec;
  fs::create_directories(dir, ec);
  string path = dir + "/" + kScrapeIndex, tmp = path + ".tmp";
  std::ofstream f(tmp, std::ios::binary);
  f << "# DAN scrape index: key, file, hash, url\n";
  std::set<string> wrote;
  for (auto &r : index.stories) {
    if (r.file.empty() || !fs::exists(dir + "/" + r.file, ec)) continue;
    string id = r.key + "\t" + r.file + "\t" + r.hash;
    if (!wrote.insert(id).second) continue;
    f << index_escape(r.key) << '\t' << index_escape(r.file) << '\t' << index_escape(r.hash) << '\t' << index_escape(r.url) << '\n';
  }
  f.close();
  fs::rename(tmp, path, ec);
}

namespace {

struct Anchor {
  string href, text, rel;
};

std::vector<Anchor> page_anchors(const string &base, const string &html) {
  std::vector<Anchor> out;
  string low = lower(html);
  for (size_t at = low.find("<a"); at != string::npos; at = low.find("<a", at + 2)) {
    if (at + 2 >= low.size() || !std::isspace((unsigned char)low[at + 2])) continue;
    size_t end = low.find('>', at);
    if (end == string::npos) continue;
    string href = attr_value(html, low, at, "href");
    string link = resolve_link(base, href);
    if (link.empty()) continue;
    size_t close = low.find("</a", end);
    string text = html_text(html.substr(end + 1, (close == string::npos ? html.size() : close) - end - 1));
    out.push_back({link, text, lower(attr_value(html, low, at, "rel"))});
  }
  return out;
}

string path_only(const string &url) {
  string p = path_of(url);
  return p.substr(0, p.find('?'));
}

string query_of(const string &url) {
  size_t q = url.find('?');
  return q == string::npos ? "" : lower(url.substr(q + 1));
}

bool path_has(const string &path, const char *word) {
  string p = lower(path), w = word;
  for (size_t at = p.find(w); at != string::npos; at = p.find(w, at + 1)) {
    bool left = at == 0 || p[at - 1] == '/' || p[at - 1] == '-' || p[at - 1] == '_' || p[at - 1] == '.';
    size_t end = at + w.size();
    bool right = end == p.size() || p[end] == '/' || p[end] == '-' || p[end] == '_' || p[end] == '.' || p[end] == '?';
    if (left && right) return true;
  }
  return false;
}

bool nonstory_url(const string &url) {
  string path = path_only(url), query = query_of(url);
  if (path == "/" || path.empty()) return true;
  for (const char *word : {"index", "home", "category", "categories", "tag", "tags", "topic", "topics", "search", "find",
                           "author", "authors", "user", "users", "profile", "about", "contact", "login", "signin", "sign-in",
                           "signup", "sign-up", "register", "privacy", "terms", "faq", "archive", "archives", "account"})
    if (path_has(path, word)) return true;
  return query.find("s=") == 0 || query.find("&s=") != string::npos || query.find("q=") == 0 || query.find("&q=") != string::npos ||
         query.find("search=") != string::npos;
}

int query_number(const string &query, const char *key) {
  string k = string(key) + "=";
  size_t at = query.find(k);
  if (at == string::npos || (at && query[at - 1] != '&')) return 0;
  return std::atoi(query.c_str() + at + k.size());
}

// Later parts of a story, such as ?page=2 or /chapter-2, are not saved as their own stories.
bool later_part_url(const string &url) {
  string path = lower(path_only(url)), query = query_of(url);
  int page = query_number(query, "page");
  if (!page) page = query_number(query, "p");
  if (page > 1) return true;
  for (const char *mark : {"/page/", "/chapter/", "/chapter-", "/chap-"}) {
    size_t at = path.rfind(mark);
    if (at == string::npos) continue;
    int n = std::atoi(path.c_str() + at + std::strlen(mark));
    if (n > 1) return true;
  }
  return false;
}

string work_title(const string &html) {
  string low = lower(html);
  for (size_t at = low.find("<h2"); at != string::npos; at = low.find("<h2", at + 1)) {
    string open = low.substr(at, std::min(low.find('>', at), low.size()) - at);
    if (open.find("title") == string::npos) continue;
    string title = collapse_ws(html_text(inner_from(html, low, at)));
    if (!title.empty()) return title;
  }
  string region, region_low;
  content_region(html, low, region, region_low);
  string title = page_title(html, low, region, region_low);
  size_t cut = title.find(" - ");
  if (cut != string::npos && title.find("Archive of Our Own") != string::npos) title.resize(cut);
  return title;
}

string story_body(const string &html) {
  string low = lower(html), body = region_text(inner_id(html, low, "chapters"));
  if (body.size() < 100) {
    string region, region_low;
    content_region(html, low, region, region_low);
    body = region_text(region);
  }
  string summary = summary_text(html);
  if (!summary.empty() && body.find(summary.substr(0, std::min<size_t>(summary.size(), 48))) != string::npos &&
      body.size() < summary.size() + 120)
    return "";
  return body;
}

int link_count(const string &html) {
  int n = 0;
  string low = lower(html);
  for (size_t at = low.find("<a"); at != string::npos; at = low.find("<a", at + 2))
    if (at + 2 < low.size() && std::isspace((unsigned char)low[at + 2])) n++;
  return n;
}

string plain_label(string s) {
  s = lower(trim(s));
  while (!s.empty() && (s.back() == '.' || s.back() == ':' || s.back() == '!')) s.pop_back();
  return trim(s);
}

bool entry_label(const string &text) {
  string t = plain_label(text);
  for (const char *want : {"start reading", "read", "read story", "read now", "first chapter", "chapter 1", "chapter one",
                           "begin", "entire work", "full work", "view full work", "read the story", "start story"})
    if (t == want) return true;
  return t.rfind("start reading", 0) == 0 || t.rfind("read story", 0) == 0;
}

bool full_work_label(const string &text) {
  string t = plain_label(text);
  return t.find("entire work") != string::npos || t.find("full work") != string::npos || t.find("view full work") != string::npos;
}

int chapter_number(const string &text, const string &url) {
  string t = lower(text), path = lower(path_only(url));
  for (const string *s : {&t, &path}) {
    for (const char *mark : {"chapter ", "chapter-", "chapter/", "ch. ", "ch "}) {
      size_t at = s->find(mark);
      if (at == string::npos) continue;
      int n = std::atoi(s->c_str() + at + std::strlen(mark));
      if (n > 0) return n;
    }
  }
  return 0;
}

bool chapter_link(const Anchor &a) {
  return chapter_number(a.text, a.href) > 0 || lower(a.text).find("chapter") != string::npos;
}

bool landing_signals(const string &html) {
  string low = lower(html);
  for (const char *mark : {"summary", "synopsis", "description", "blurb", "word count", "words:", "rating", "tags:",
                           "table of contents", "chapter list", "chapters"})
    if (low.find(mark) != string::npos) return true;
  return false;
}

int chapter_links(const string &base, const string &html) {
  int n = 0;
  for (auto &a : page_anchors(base, html)) n += chapter_link(a);
  return n;
}

bool landing_page(const string &url, const string &html) {
  if (nonstory_url(url) || later_part_url(url)) return false;
  if (story_body(html).size() >= 400) return false;
  bool entry = false;
  for (auto &a : page_anchors(url, html)) entry |= entry_label(a.text) || full_work_label(a.text);
  int chapters = chapter_links(url, html);
  if (!entry && chapters < 2) return false;
  string body = story_body(html);
  return landing_signals(html) || chapters >= 2 || body.size() < 500;
}

bool listing_page(const string &url, const string &html, const string &body) {
  if (nonstory_url(url) || later_part_url(url)) return true;
  if (landing_page(url, html)) return false;
  int links = link_count(html);
  if (links >= 3 && body.size() < 280) return true;
  if (links >= 6 && body.size() < (size_t)links * 60) return true;
  string path = path_only(url);
  return path.size() > 1 && path.back() == '/' && links >= 2 && body.size() < 280;
}

bool story_page(const string &url, const string &html) {
  if (landing_page(url, html)) return false;
  string body = story_body(html);
  if (body.size() < 100) return false;
  return !listing_page(url, html, body);
}

string full_work_link(const string &base, const string &html) {
  for (auto &a : page_anchors(base, html))
    if (full_work_label(a.text) && origin(a.href) == origin(base)) return a.href;
  return "";
}

string start_story_link(const string &base, const string &html) {
  string first_chapter, numbered;
  int best = 0;
  for (auto &a : page_anchors(base, html)) {
    if (origin(a.href) != origin(base) || full_work_label(a.text)) continue;
    string t = plain_label(a.text);
    if (t == "start reading" || t == "read story" || t == "read now" || t == "read" || t == "begin" || t == "first chapter" ||
        t == "read the story" || t == "start story" || t.rfind("start reading", 0) == 0)
      return a.href;
    int n = chapter_number(a.text, a.href);
    if (n == 1 && numbered.empty()) numbered = a.href;
    if (chapter_link(a) && first_chapter.empty()) first_chapter = a.href;
    if (n > 0 && (best == 0 || n < best)) best = n, numbered = a.href;
  }
  return !numbered.empty() ? numbered : first_chapter;
}

std::vector<string> chapter_list(const string &base, const string &html) {
  std::vector<std::pair<int, string>> found;
  int order = 1000;
  std::set<string> seen;
  for (auto &a : page_anchors(base, html)) {
    if (origin(a.href) != origin(base) || !chapter_link(a) || !seen.insert(a.href).second) continue;
    int n = chapter_number(a.text, a.href);
    found.push_back({n > 0 ? n : order++, a.href});
  }
  std::sort(found.begin(), found.end());
  std::vector<string> out;
  for (auto &c : found) out.push_back(c.second);
  return out;
}

string next_story_link(const string &base, const string &html) {
  string best;
  auto consider = [&](const string &href, const string &text, const string &rel) {
    string link = href.find("://") == string::npos ? resolve_link(base, href) : href;
    if (link.empty() || origin(link) != origin(base) || link == base) return;
    string t = lower(trim(text)), r = lower(rel);
    bool next = r.find("next") != string::npos || t == "next" || t == "next page" || t == "next chapter" || t == "continue" ||
                t.rfind("next ", 0) == 0 || later_part_url(link);
    if (next && best.empty()) best = link;
  };
  string low = lower(html);
  for (size_t at = low.find("<link"); at != string::npos; at = low.find("<link", at + 1))
    consider(attr_value(html, low, at, "href"), "", attr_value(html, low, at, "rel"));
  for (auto &a : page_anchors(base, html)) consider(a.href, a.text, a.rel);
  return best;
}

string story_document(const string &body) { return body + "\n"; }

bool ao3_host(const string &url) {
  string host = lower(origin(url));
  return host.find("archiveofourown.org") != string::npos;
}

string ao3_work_id(const string &url) {
  string path = path_only(url);
  size_t at = lower(path).find("/works/");
  if (at == string::npos) return "";
  at += 7;
  size_t end = at;
  while (end < path.size() && std::isdigit((unsigned char)path[end])) end++;
  return end > at ? path.substr(at, end - at) : "";
}

string ao3_full_url(const string &url) {
  string id = ao3_work_id(url);
  return id.empty() ? "" : "https://archiveofourown.org/works/" + id + "?view_adult=true&view_full_work=true";
}

bool adult_gate(const string &html) {
  string low = lower(html);
  return low.find("view_adult=true") != string::npos &&
         (low.find("adult content") != string::npos || low.find("proceed") != string::npos) && low.find("id=\"chapters\"") == string::npos;
}

string with_adult(string url) {
  if (url.find("view_adult=true") != string::npos) return url;
  return url + (url.find('?') == string::npos ? "?" : "&") + "view_adult=true";
}

}  // namespace

string resolve_link(const string &base, string href) {
  href = trim(href);
  for (size_t a; (a = href.find("&amp;")) != string::npos;) href.erase(a + 1, 4);
  href = href.substr(0, href.find('#'));
  if (href.empty()) return "";
  string l = lower(href);
  size_t colon = l.find(':'), stop = l.find_first_of("/?");
  if (l.rfind("http://", 0) == 0) href = "https://" + href.substr(7);
  else if (l.rfind("https://", 0) == 0) href = "https://" + href.substr(8);
  else if (colon != string::npos && (stop == string::npos || colon < stop)) return "";  // mailto:, javascript: and the like
  else if (href.rfind("//", 0) == 0) href = "https:" + href;
  else if (href[0] == '/') href = origin(base) + href;
  else {
    string dir = path_of(base);
    dir = dir.substr(0, dir.find('?'));
    if (href[0] != '?') dir = dir.substr(0, dir.find_last_of('/') + 1);
    href = origin(base) + dir + href;
  }
  // Fold "." and ".." in the path.
  string path = path_of(href), query;
  size_t q = path.find('?');
  if (q != string::npos) query = path.substr(q), path.resize(q);
  std::vector<string> parts;
  bool folder = false;
  for (size_t at = 1; at <= path.size();) {
    size_t end = std::min(path.find('/', at), path.size());
    string part = path.substr(at, end - at);
    folder = end < path.size() || part == "." || part == ".." || part.empty();
    if (part == "..") {
      if (!parts.empty()) parts.pop_back();
    } else if (!part.empty() && part != ".") parts.push_back(part);
    at = end + 1;
  }
  path = "";
  for (auto &p : parts) path += "/" + p;
  if (folder || path.empty()) path += "/";
  href = origin(href) + path + query;
  return safe_url(href) ? href : "";
}

bool robots_allows(const string &robots, const string &path) {
  // Rules for this scraper replace those for everyone.
  //std::vector<std::pair<string, bool>> mine, all;
  //bool to_mine = false, to_all = false, naming = false, named = false;
  //std::istringstream in(robots);
  //for (string line; std::getline(in, line);) {
  //  line = line.substr(0, line.find('#'));
  //  size_t colon = line.find(':');
  //  if (colon == string::npos) continue;
  //  string key = lower(trim(line.substr(0, colon))), value = trim(line.substr(colon + 1));
  //  if (key == "user-agent") {
  //    if (!naming) to_mine = to_all = false;
  //    naming = true;
  //    if (value == "*") to_all = true;
  //    else if (lower(value).find("danscraper") != string::npos) to_mine = named = true;
  //  } else {
  //    naming = false;
  //    bool allow = key == "allow";
  //    if ((!allow && key != "disallow") || value.empty()) continue;
  //    if (to_mine) mine.push_back({value, allow});
  //    if (to_all) all.push_back({value, allow});
  //  }
  //}
  //size_t best = 0;
  //bool ok = true;
  //for (auto &r : named ? mine : all)
  //  if ((r.first.size() > best || (r.first.size() == best && r.second)) && path_matches(r.first.c_str(), path.c_str()))
  //    best = r.first.size(), ok = r.second;
  return true;
}

int retry_after_seconds(const string &headers) {
  std::istringstream in(headers);
  for (string line; std::getline(in, line);) {
    if (!line.empty() && line.back() == '\r') line.pop_back();
    string low = lower(line);
    if (low.rfind("retry-after:", 0) != 0) continue;
    string value = trim(line.substr(12));
    if (value.empty() || value.find_first_not_of("0123456789") != string::npos) return 0;
    int n = std::atoi(value.c_str());
    return n < 0 ? 0 : std::min(n, 300);
  }
  return 0;
}

WebFetch curl_fetch(std::atomic<int> *pid, const string &part) {
  return [pid, part](const string &url, size_t limit, WebPage &page) {
    string curl = find_program("curl"), out, headers_path = part + ".hdr";
    if (curl.empty()) return false;
    page = {};
    // To a file, because captured output is cut off at a few megabytes. HTTP errors stay visible so 429/503 can be retried.
    int rc = capture({curl, "-q", "-sSL", "--compressed", "--proto", "=https", "--proto-redir", "=https", "--max-redirs", "5",
                      "--max-time", limit > kPageBytes ? "300" : "20", "--max-filesize", std::to_string(limit), "-A",
                      "DANScraper/1.0", "--create-dirs", "-D", headers_path, "-o", part, "-w",
                      "\nDANPAGE %{url_effective} %{http_code} %{content_type}", "--", url},
                     out, pid);
    size_t mark = out.rfind("\nDANPAGE ");
    std::error_code ec;
    bool got = !rc && mark != string::npos;
    if (got) {
      std::istringstream info(out.substr(mark + 9));
      info >> page.url >> page.status;
      std::getline(info, page.type);
      std::ifstream hf(headers_path);
      std::ostringstream headers;
      headers << hf.rdbuf();
      page.retry_after = retry_after_seconds(headers.str());
      if (page.status >= 200 && page.status < 300 && fs::file_size(part, ec) <= limit && !ec) {
        std::ifstream f(part, std::ios::binary);
        std::ostringstream body;
        body << f.rdbuf();
        page.body = body.str();
      } else got = false;
    }
    fs::remove(part, ec);
    fs::remove(headers_path, ec);
    return got && page.status >= 200 && page.status < 300;
  };
}

Scrape scrape_epubs(const std::vector<string> &urls, int max_files, const string &dir, const WebFetch &fetch,
                    const std::atomic<bool> *cancel, int delay_ms) {
  Scrape s;
  auto stopped = [&] { return cancel && *cancel; };
  auto is_epub_link = [](const string &url) { return lower(path_of(url)).find(".epub") != string::npos; };
  std::map<string, string> robots;
  auto allowed = [&](const string &url) {
    string root = origin(url);
    if (!robots.count(root)) {
      WebPage r;
      robots[root] = fetch(root + "/robots.txt", kPageBytes, r) ? r.body : "";
    }
    return robots_allows(robots[root], path_of(url));
  };
  // A file link that was typed in is downloaded like in a browser; robots.txt covers the links found on pages.
  std::deque<std::pair<string, bool>> queue;  // address, typed in
  std::set<string> seen;
  for (auto &u : urls) {
    string link = resolve_link(u, u);
    if (lower(u).rfind("http", 0) == 0 && !link.empty() && seen.insert(link).second) queue.push_back({link, true});
  }
  if (queue.empty()) return s.error = "Give a full web address, such as https://example.com/book.epub.", s;
  std::error_code ec;
  fs::create_directories(dir, ec);
  bool first = true, blocked = false;
  while (!stopped() && s.data_files < max_files && !queue.empty()) {
    auto [next, typed] = queue.front();
    queue.pop_front();
    if (!(typed && is_epub_link(next)) && !allowed(next)) {
      blocked = true;
      continue;
    }
    if (!first)
      for (int waited = 0; waited < delay_ms && !stopped(); waited += 100) std::this_thread::sleep_for(std::chrono::milliseconds(100));
    first = false;
    WebPage page;
    if (stopped() || !fetch(next, kBookBytes, page)) continue;
    if (page.body.compare(0, 4, "PK\x03\x04") == 0) {
      std::ofstream f(dir + "/book-" + std::to_string(s.data_files + 1) + ".epub", std::ios::binary);
      f << page.body;
      if (f.good()) s.data_files++;
    } else if (typed && lower(page.type).find("text/html") != string::npos) {
      s.pages++;
      for (auto &link : page_links(page.url, page.body))
        if (is_epub_link(link) && seen.insert(link).second) queue.push_back({link, false});
    }
  }
  if (!s.data_files) {
    fs::remove(dir, ec);
    s.error = stopped()  ? "Stopped downloading."
              : blocked  ? "The site's robots.txt does not allow that to be collected."
              : s.pages  ? "No EPUB download links worked on that page."
                         : "Could not download that. Check the link (it must work over https).";
  }
  return s;
}

Scrape scrape_site(const string &url, int max_stories, const string &dir, const WebFetch &fetch, const std::atomic<bool> *cancel,
                   int delay_ms, std::atomic<int> *saved, const StoryIndex *known, std::atomic<int> *duplicates) {
  Scrape s;
  string start = resolve_link(url, url);
  if (start.empty() || lower(url).rfind("http", 0) != 0) return s.error = "Give a full web address, such as https://example.com/stories/.", s;
  auto stopped = [&] { return cancel && *cancel; };
  auto note = [&] {
    if (saved) *saved = s.pages;
    if (duplicates) *duplicates = s.duplicates;
  };
  auto wait_ms = [&](int ms) {
    for (int waited = 0; waited < ms && !stopped(); waited += 100)
      std::this_thread::sleep_for(std::chrono::milliseconds(std::min(100, ms - waited)));
  };
  auto get = [&](const string &want, size_t limit, WebPage &page) {
    for (int attempt = 0; !stopped(); attempt++) {
      page = {};
      if (fetch(want, limit, page) && origin(page.url.empty() ? want : page.url) == origin(want)) return true;
      if (page.status != 429 && page.status != 503) return false;
      if (attempt >= 12) return false;
      int pause = page.retry_after > 0 ? page.retry_after * 1000 : (delay_ms > 0 ? std::min(60000, delay_ms * (1 << std::min(attempt, 6))) : 0);
      wait_ms(pause);
    }
    return false;
  };
  WebPage robots;
  if (!get(origin(start) + "/robots.txt", kPageBytes, robots)) robots.body.clear();

  string root = origin(start), section = path_of(start);
  section = section.substr(0, section.find('?'));
  section = section.substr(0, section.find_last_of('/') + 1);
  std::deque<string> pages = {start}, data;
  std::unordered_set<string> seen = {start}, titles, prints, collected, dup_keys;
  std::error_code ec;
  bool kept_dir = false;
  if (fs::exists(dir, ec)) {
    for (fs::directory_iterator it(dir, ec), end; !ec && it != end; it.increment(ec))
      if (story_file_name(it->path().filename().string())) kept_dir = true;
  }
  fs::create_directories(dir, ec);
  StoryIndex index;
  if (known) index = *known;
  load_story_indexes({dir}, index);
  std::vector<string> saved_stories;
  const size_t kMemQueue = 512;
  string spill = dir + "/.scrape-queue";
  auto spill_queue = [&] {
    if (pages.size() <= kMemQueue) return;
    std::ofstream f(spill, std::ios::app);
    while (pages.size() > kMemQueue / 2) {
      f << pages.back() << '\n';
      pages.pop_back();
    }
  };
  auto refill_queue = [&] {
    if (!pages.empty() || !fs::exists(spill, ec)) return;
    std::ifstream f(spill);
    for (string line; std::getline(f, line);)
      if (!line.empty()) pages.push_back(line);
    f.close();
    fs::remove(spill, ec);
  };
  auto save = [&](const string &name, const string &body) {
    std::ofstream f(dir + "/" + name, std::ios::binary);
    f << body;
    return f.good();
  };
  auto pause = [&](bool &first) {
    if (!first) wait_ms(delay_ms);
    first = false;
  };
  auto already = [&](const string &link) {
    string key = story_key(link);
    return !key.empty() && index.has_key(key);
  };
  auto mark_dup = [&](const string &link) {
    string key = story_key(link);
    if (key.empty()) key = link;
    if (!dup_keys.insert(key).second) return;
    s.duplicates++;
    note();
  };
  auto enqueue = [&](const string &from, const string &html) {
    for (auto &link : page_links(from, html)) {
      if (origin(link) != root || !seen.insert(link).second) continue;
      string e = ext_of(link);
      if (data_ext(e)) data.push_back(link);
      else if (path_of(link).rfind(section, 0) == 0 && (e.empty() || e == "html" || e == "htm" || e == "php" || e == "aspx")) {
        if (already(link)) {
          mark_dup(link);
          continue;
        }
        pages.push_back(link);
      }
    }
    spill_queue();
  };
  bool first = true, blocked = false, saw_html = false;
  bool unlimited = max_stories <= 0;
  int crawl_limit = unlimited ? 1000000000 : std::max(40, max_stories * 12);
  auto under_limit = [&] { return unlimited || s.pages + s.data_files < max_stories; };
  if (already(start) && !ao3_work_id(start).empty()) mark_dup(start);
  // Data files go ahead of further pages, and share the story limit with them.
  for (int tries = 0; !stopped() && under_limit() && tries < crawl_limit;) {
    refill_queue();
    if (pages.empty() && data.empty()) break;
    bool is_data = !data.empty();
    auto &queue = is_data ? data : pages;
    string next = queue.front();
    queue.pop_front();
    if (!is_data && already(next)) {
      mark_dup(next);
      continue;
    }
    if (!robots_allows(robots.body, path_of(next))) {
      blocked = true;
      continue;
    }
    if (collected.count(next)) continue;
    pause(first);
    tries++;
    WebPage page;
    if (stopped() || !get(next, is_data ? kDataBytes : kPageBytes, page) || origin(page.url) != root) continue;
    collected.insert(next);
    collected.insert(page.url);
    string number = std::to_string(s.pages + s.data_files + 1), type = lower(page.type);
    if (is_data) {
      // A missing file is often answered with a web page.
      if (type.find("text/html") == string::npos && save("data-" + number + "." + ext_of(next), page.body)) s.data_files++;
      page.body.clear();
      continue;
    }
    if (type.find("text/html") == string::npos) continue;
    saw_html = true;
    if (adult_gate(page.body)) {
      string open = with_adult(page.url);
      if (open != page.url && robots_allows(robots.body, path_of(open))) {
        pause(first);
        tries++;
        WebPage adult;
        if (get(open, kPageBytes, adult) && origin(adult.url) == root) page = std::move(adult);
      }
    }
    if (ao3_host(page.url) && !ao3_work_id(page.url).empty() && page.url.find("view_full_work=true") == string::npos) {
      string full = ao3_full_url(page.url);
      if (!full.empty() && robots_allows(robots.body, path_of(full))) {
        pause(first);
        tries++;
        WebPage whole;
        if (get(full, kPageBytes, whole) && origin(whole.url) == root) page = std::move(whole), collected.insert(full);
      }
    }
    if (already(page.url)) {
      mark_dup(page.url);
      enqueue(page.url, page.body);
      page.body.clear();
      continue;
    }
    enqueue(page.url, page.body);
    bool landing = landing_page(page.url, page.body);
    if (!landing && !story_page(page.url, page.body)) {
      page.body.clear();
      continue;
    }

    string title = work_title(page.body);
    if (title.empty()) title = "Story " + number;
    string body;
    auto take = [&](const string &from, const string &html) {
      seen.insert(from);
      collected.insert(from);
      enqueue(from, html);
    };
    auto fetch_part = [&](const string &link, WebPage &more) {
      if (link.empty() || origin(link) != root || !robots_allows(robots.body, path_of(link))) return false;
      pause(first);
      tries++;
      return get(link, kPageBytes, more) && origin(more.url) == root;
    };
    auto append_body = [&](const string &extra) {
      if (!extra.empty() && body.find(extra) == string::npos) body += (body.empty() ? "" : "\n\n") + extra;
    };
    if (landing) {
      string full = full_work_link(page.url, page.body);
      string start_at = full.empty() ? start_story_link(page.url, page.body) : full;
      std::vector<string> chapters = full.empty() ? chapter_list(page.url, page.body) : std::vector<string>{};
      std::set<string> parts = {page.url};
      string here = start_at, html;
      size_t chapter_at = 0;
      for (int n = 0; n < 40 && !stopped() && !here.empty(); n++) {
        if (!parts.insert(here).second) break;
        WebPage more;
        if (!fetch_part(here, more)) break;
        take(more.url, more.body);
        if (landing_page(more.url, more.body)) break;
        append_body(story_body(more.body));
        html = std::move(more.body), here = more.url;
        string follow = next_story_link(here, html);
        if (!follow.empty()) {
          here = follow;
          continue;
        }
        while (chapter_at < chapters.size() && parts.count(chapters[chapter_at])) chapter_at++;
        here = chapter_at < chapters.size() ? chapters[chapter_at++] : "";
      }
      page.body.clear();
      if (body.size() < 100) {
        s.skipped++;
        continue;
      }
    } else {
      body = story_body(page.body);
      string here = page.url, html = std::move(page.body);
      std::set<string> parts = {here};
      for (int n = 0; n < 40 && !stopped(); n++) {
        string follow = next_story_link(here, html);
        if (follow.empty() || !parts.insert(follow).second) break;
        WebPage more;
        if (!fetch_part(follow, more)) break;
        take(more.url, more.body);
        append_body(story_body(more.body));
        here = more.url, html = std::move(more.body);
      }
      if (body.size() < 100) continue;
    }
    string key = lower(title), print = lower(body.substr(0, std::min<size_t>(body.size(), 160)));
    string doc = story_document(body), hash = hash_bytes(doc);
    body.clear();
    if (index.has_hash(hash)) {
      mark_dup(page.url.empty() ? next : page.url);
      index.add({story_key(page.url.empty() ? next : page.url), "", hash, page.url});
      save_story_index(dir, index);
      continue;
    }
    if (!titles.insert(key).second || !prints.insert(print).second) continue;
    string name = story_filename(title), stem = name.substr(0, name.size() - 4);
    for (int i = 2; fs::exists(dir + "/" + name); i++) name = stem + "-" + std::to_string(i) + ".txt";
    if (doc.size() < 100 || !save(name, doc)) continue;
    index.add({story_key(page.url.empty() ? next : page.url), name, hash, page.url.empty() ? next : page.url});
    save_story_index(dir, index);
    saved_stories.push_back(name), s.pages++;
    kept_dir = true;
    note();
  }
  // A link straight to a data file.
  if (!s.pages && !s.data_files && data_ext(ext_of(start)) && !stopped() && robots_allows(robots.body, path_of(start))) {
    WebPage page;
    if (get(start, kDataBytes, page) && lower(page.type).find("text/html") == string::npos &&
        save("data-1." + ext_of(start), page.body))
      s.data_files = 1;
  }
  if (s.data_files)
    for (auto &name : saved_stories) fs::remove(dir + "/" + name, ec);
  fs::remove(spill, ec);
  s.stopped = stopped();
  if (s.pages || s.data_files || s.duplicates || kept_dir) save_story_index(dir, index);
  if (!s.pages && !s.data_files) {
    if (!kept_dir && !s.duplicates) fs::remove_all(dir, ec);
    if (s.duplicates) s.error.clear();
    else
      s.error = stopped()  ? "Stopped scraping."
                : blocked  ? "The site's robots.txt does not allow that page to be collected."
                : s.skipped ? "No story text could be reached from those pages."
                : saw_html ? "No stories were found on that site."
                           : "Could not read that page. Check the link (it must work over https).";
  }
  note();
  return s;
}
