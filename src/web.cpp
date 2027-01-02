#include "web.h"

#include "json.h"
#include "models.h"
#include "store.h"

#include <algorithm>
#include <cctype>
#include <sstream>
#include <cstdio>
#include <cstdlib>

const std::vector<SearchEngine> &search_engines() {
  static const std::vector<SearchEngine> e = {
      {"bing", "Bing", "https://www.bing.com/search?q="},
      {"duckduckgo", "DuckDuckGo", "https://duckduckgo.com/?q="},
      {"google", "Google", "https://www.google.com/search?q="},
      {"wikipedia", "Wikipedia", "https://en.wikipedia.org/w/index.php?search="},
  };
  return e;
}

const SearchEngine &search_engine(const std::string &id) {
  std::string l = lower(trim(id));
  if (l == "ddg") l = "duckduckgo";
  for (auto &e : search_engines())
    if (l == e.id) return e;
  return search_engines()[0];
}

std::vector<Browser> browsers() {
  std::vector<Browser> v;
  std::string def = find_program("xdg-open");
  if (!def.empty()) v.push_back({"default", "Default browser", def});
  static const char *known[][2] = {{"firefox", "Firefox"},       {"google-chrome", "Chrome"},   {"chromium", "Chromium"},
                                   {"chromium-browser", "Chromium"}, {"brave-browser", "Brave"}, {"brave", "Brave"},
                                   {"brave-browser-stable", "Brave"}, {"brave-browser-beta", "Brave"}, {"microsoft-edge", "Edge"},
                                   {"vivaldi", "Vivaldi"},       {"opera", "Opera"},           {"librewolf", "LibreWolf"},
                                   {"waterfox", "Waterfox"},     {"floorp", "Floorp"},         {"zen-browser", "Zen"},
                                   {"epiphany", "GNOME Web"},    {"falkon", "Falkon"}};
  for (auto &k : known) {
    std::string p = find_program(k[0]);
    if (p.empty()) continue;
    bool dup = false;
    for (auto &b : v) dup |= b.name == k[1];
    if (!dup) v.push_back({k[0], k[1], p});
  }
  return v;
}

std::string url_encode(const std::string &s) {
  std::string o;
  for (unsigned char c : s) {
    if (std::isalnum(c) || c == '-' || c == '_' || c == '.' || c == '~') o += (char)c;
    else if (c == ' ') o += '+';
    else {
      char b[4];
      snprintf(b, sizeof b, "%%%02X", c);
      o += b;
    }
  }
  return o;
}

static std::string url_decode(const std::string &s) {
  std::string o;
  for (size_t i = 0; i < s.size(); i++) {
    if (s[i] == '%' && i + 2 < s.size() && std::isxdigit((unsigned char)s[i + 1]) && std::isxdigit((unsigned char)s[i + 2])) {
      o += (char)std::strtol(s.substr(i + 1, 2).c_str(), nullptr, 16);
      i += 2;
    } else o += s[i] == '+' ? ' ' : s[i];
  }
  return o;
}

static std::string base64url(const std::string &s) {
  std::string o;
  unsigned acc = 0;
  int bits = 0;
  for (unsigned char c : s) {
    int v = c >= 'A' && c <= 'Z' ? c - 'A' : c >= 'a' && c <= 'z' ? c - 'a' + 26 : c >= '0' && c <= '9' ? c - '0' + 52
            : c == '-' || c == '+' ? 62 : c == '_' || c == '/' ? 63 : -1;
    if (v < 0) break;
    acc = acc << 6 | v;
    bits += 6;
    if (bits >= 8) bits -= 8, o += (char)(acc >> bits & 0xFF);
  }
  return o;
}

static void put_utf8(std::string &o, unsigned cp) {
  if (cp < 0x80) o += (char)cp;
  else if (cp < 0x800) o += (char)(0xC0 | cp >> 6), o += (char)(0x80 | (cp & 63));
  else if (cp < 0x10000) o += (char)(0xE0 | cp >> 12), o += (char)(0x80 | (cp >> 6 & 63)), o += (char)(0x80 | (cp & 63));
  else if (cp < 0x110000)
    o += (char)(0xF0 | cp >> 18), o += (char)(0x80 | (cp >> 12 & 63)), o += (char)(0x80 | (cp >> 6 & 63)), o += (char)(0x80 | (cp & 63));
}

static std::string entities(const std::string &s) {
  static const std::pair<const char *, unsigned> named[] = {{"amp", '&'}, {"lt", '<'}, {"gt", '>'}, {"quot", '"'}, {"apos", '\''},
                                                            {"nbsp", ' '}, {"ensp", ' '}, {"emsp", ' '}, {"mdash", 0x2014},
                                                            {"ndash", 0x2013}, {"hellip", 0x2026}, {"rsquo", 0x2019},
                                                            {"lsquo", 0x2018}, {"ldquo", 0x201C}, {"rdquo", 0x201D}, {"middot", 0xB7}};
  std::string o;
  for (size_t i = 0; i < s.size(); i++) {
    if (s[i] == '&') {
      size_t e = s.find(';', i);
      if (e != std::string::npos && e - i <= 10 && e > i + 1) {
        std::string n = s.substr(i + 1, e - i - 1);
        unsigned cp = 0;
        if (n[0] == '#') cp = (unsigned)std::strtoul(n.c_str() + (n.size() > 1 && (n[1] == 'x' || n[1] == 'X') ? 2 : 1), nullptr,
                                                     n.size() > 1 && (n[1] == 'x' || n[1] == 'X') ? 16 : 10);
        else
          for (auto &k : named)
            if (n == k.first) cp = k.second;
        if (cp) {
          put_utf8(o, cp);
          i = e;
          continue;
        }
      }
    }
    o += s[i];
  }
  return o;
}

std::string html_text(const std::string &html) {
  std::string o;
  for (size_t i = 0; i < html.size(); i++) {
    if (html[i] == '<') {
      size_t e = html.find('>', i);
      if (e == std::string::npos) break;
      std::string tag = lower(html.substr(i + 1, std::min<size_t>(e - i - 1, 8)));
      for (const char *skip : {"script", "style"})
        if (tag.rfind(skip, 0) == 0) {
          size_t end = html.find(std::string("</") + skip, e);
          if (end == std::string::npos) return trim(entities(o));
          e = html.find('>', end);
          if (e == std::string::npos) return trim(entities(o));
        }
      for (const char *br : {"p", "/p", "br", "div", "/div", "li", "/li", "tr", "/tr", "h1", "h2", "h3", "/h"})
        if (tag.rfind(br, 0) == 0) {
          o += ' ';
          break;
        }
      i = e;
      continue;
    }
    o += html[i];
  }
  o = entities(o);
  std::string r;
  for (char c : o) {
    bool ws = c == ' ' || c == '\n' || c == '\r' || c == '\t';
    if (ws) {
      if (!r.empty() && r.back() != ' ') r += ' ';
    } else r += c;
  }
  return trim(r);
}

bool safe_url(const std::string &url) {
  if (url.size() > 1000 || (url.rfind("https://", 0) != 0 && url.rfind("http://", 0) != 0)) return false;
  for (unsigned char c : url)
    if (c <= 32 || c >= 127 || c == '"' || c == '<' || c == '>' || c == '\\') return false;
  size_t h = url.find("//") + 2;
  return h < url.size() && url[h] != '/';
}

static std::string between(const std::string &s, const std::string &a, const std::string &b, size_t from = 0) {
  size_t i = s.find(a, from);
  if (i == std::string::npos) return "";
  i += a.size();
  size_t e = s.find(b, i);
  return e == std::string::npos ? "" : s.substr(i, e - i);
}

static std::string param(const std::string &url, const std::string &k) {
  for (const char *sep : {"?", "&"}) {
    size_t i = url.find(sep + k + "=");
    if (i == std::string::npos) continue;
    i += k.size() + 2;
    return url.substr(i, url.find('&', i) - i);
  }
  return "";
}

static std::string inner(const std::string &s, size_t at, const std::string &close) {
  size_t a = s.find('>', at);
  if (a == std::string::npos) return "";
  size_t e = s.find(close, a);
  return e == std::string::npos ? "" : html_text(s.substr(a + 1, e - a - 1));
}

std::string clean_untrusted(const std::string &text, size_t limit) {
  std::string o;
  for (unsigned char c : text) {
    if (c == '\r') continue;
    if (c == '\t') o += ' ';
    else if (c == '\n' || (c >= 32 && c != 127)) o += (char)c;
  }
  // Keep outside text from looking like model control markup.
  for (const char *m : {"<|", "|>", "<tool_call", "</tool_call", "<think", "</think", "<function=", "<parameter=", "[INST]", "[/INST]", "<<SYS>>", "<start_of_turn", "<end_of_turn", "[Untrusted content]"}) {
    std::string k = m;
    for (size_t i; (i = o.find(k)) != std::string::npos;) o[i] = '(';
  }
  if (o.size() > limit) {
    size_t n = limit;
    while (n > 0 && ((unsigned char)o[n] & 0xC0) == 0x80) n--;
    o = o.substr(0, n) + "...";
  }
  return trim(o);
}

static void add(std::vector<WebResult> &v, std::string title, std::string url, std::string snippet) {
  if (v.size() >= 6 || title.empty() || !safe_url(url)) return;
  for (auto &r : v)
    if (r.url == url) return;
  v.push_back({clean_untrusted(title, 120), url, clean_untrusted(snippet, 320)});
}

std::vector<WebResult> parse_results(const std::string &engine, const std::string &body) {
  std::vector<WebResult> v;
  if (engine == "wikipedia") {
    try {
      common_json j = common_json::parse(body);
      const common_json &list = j.at("query").at("pages");
      std::vector<std::pair<int, size_t>> order;
      for (size_t i = 0; i < list.size(); i++) order.push_back({list[i].value("index", 99), i});
      std::sort(order.begin(), order.end());
      for (auto &o : order) {
        const common_json &pg = list[o.second];
        std::string t = pg.value("title", "");
        std::string slug = t;
        for (char &c : slug)
          if (c == ' ') c = '_';
        add(v, t, "https://en.wikipedia.org/wiki/" + url_encode(slug), html_text(pg.value("extract", "")));
      }
    } catch (const std::exception &) {
    }
    return v;
  }
  if (engine == "bing") {
    const std::string mark = "class=\"b_algo\"";
    for (size_t i = body.find(mark); i != std::string::npos;) {
      size_t next = body.find(mark, i + 1);
      std::string b = body.substr(i, next == std::string::npos ? std::string::npos : next - i);
      i = next;
      size_t h = b.find("<h2");
      if (h == std::string::npos) continue;
      std::string head = between(b, "<h2", "</h2>", h);
      std::string url = entities(between(head, "href=\"", "\""));
      std::string u = param(url, "u");
      if (url.find("bing.com/ck/") != std::string::npos && u.rfind("a1", 0) == 0) url = base64url(u.substr(2));
      size_t a = head.find("<a");
      std::string title = a == std::string::npos ? html_text(head) : inner(head, a, "</a>");
      size_t p = b.find("<p", h);
      add(v, title, url, p == std::string::npos ? "" : inner(b, p, "</p>"));
    }
    return v;
  }
  if (engine == "duckduckgo") {
    const std::string mark = "class=\"result__a\"";
    for (size_t i = body.find(mark); i != std::string::npos;) {
      size_t next = body.find(mark, i + 1);
      size_t start = body.rfind("<a", i);
      std::string b = body.substr(start == std::string::npos ? i : start);
      if (next != std::string::npos) b.resize(next - (start == std::string::npos ? i : start));
      i = next;
      std::string url = entities(between(b, "href=\"", "\""));
      std::string u = param(url, "uddg");
      if (!u.empty()) url = url_decode(u);
      else if (url.rfind("//", 0) == 0) url = "https:" + url;
      if (url.find("duckduckgo.com/y.js") != std::string::npos) continue;
      size_t s = b.find("result__snippet");
      add(v, inner(b, 0, "</a>"), url, s == std::string::npos ? "" : inner(b, s, "</a>"));
    }
    return v;
  }
  if (engine == "google") {
    for (size_t h = body.find("<h3"); h != std::string::npos; h = body.find("<h3", h + 1)) {
      size_t a = body.rfind("<a ", h);
      if (a == std::string::npos || h - a > 4000) continue;
      std::string url = entities(between(body.substr(a, h - a), "href=\"", "\""));
      if (url.rfind("/url?", 0) == 0) url = url_decode(param(url, "q"));
      if (url.find("google.com/") != std::string::npos) continue;
      size_t s = body.find("VwiC3b", h);
      size_t nx = body.find("<h3", h + 1);
      add(v, inner(body, h, "</h3>"), url, s != std::string::npos && s < nx ? inner(body, s, "</div>") : "");
    }
  }
  return v;
}

static std::string fetch(const std::string &url, const char *agent, std::atomic<int> *pid) {
  std::string curl = find_program("curl"), out;
  if (curl.empty()) return "";
  if (capture({curl, "-q", "-fsSL", "--proto", "=https", "--proto-redir", "=https", "--max-time", "12", "--max-filesize", "4000000",
               "-A", agent, "-H", "Accept-Language: en-US,en;q=0.8", "--", url},
              out, pid))
    return "";
  return out;
}

static std::vector<std::string> words_of(const std::string &q) {
  std::vector<std::string> w;
  std::istringstream in(q);
  for (std::string x; in >> x;) w.push_back(x);
  return w;
}

static bool filler(const std::string &w) {
  static const char *f[] = {"the", "a", "an", "what", "is", "are", "was", "how", "to", "do", "does", "i", "of", "in", "on", "for",
                            "about", "latest", "newest", "current", "best", "new", "and", "or", "with", "who", "when", "where",
                            "why", "which", "my", "me", "can", "you", "it", "this", "that", "at", "by", "from"};
  std::string l = lower(w);
  for (auto x : f)
    if (l == x) return true;
  return false;
}

// Moves leading filler words to the end, since some engines weigh the first word most.
static std::string tidy_query(const std::string &q) {
  auto w = words_of(q);
  size_t i = 0;
  while (i < w.size() && filler(w[i])) i++;
  if (i == 0 || i == w.size()) return q;
  std::string o;
  for (size_t k = i; k < w.size(); k++) o += (o.empty() ? "" : " ") + w[k];
  for (size_t k = 0; k < i; k++) {
    std::string l = lower(w[k]);
    if (l == "latest" || l == "newest" || l == "current" || l == "best" || l == "new") o += " " + w[k];
  }
  return o;
}

static std::vector<WebResult> relevant(std::vector<WebResult> r, const std::string &q) {
  std::vector<std::string> keys;
  for (auto &w : words_of(q)) {
    std::string l;
    for (unsigned char c : lower(w))
      if (std::isalnum(c) || c >= 0x80) l += (char)c;
    if (l.size() >= 3 && !filler(l)) keys.push_back(l);
  }
  if (keys.empty()) return r;
  std::vector<WebResult> o;
  for (auto &x : r) {
    std::string t = lower(x.title + " " + x.snippet + " " + x.url);
    for (auto &k : keys)
      if (t.find(k) != std::string::npos) {
        o.push_back(x);
        break;
      }
  }
  return o;
}

std::vector<WebResult> web_search(const std::string &engine, const std::string &query, std::string &used, std::string &error,
                                  std::atomic<int> *pid, const std::atomic<bool> *cancel) {
  if (find_program("curl").empty()) {
    error = "curl is not installed.";
    return {};
  }
  std::string tidy = tidy_query(query), q = url_encode(tidy);
  std::vector<std::string> order = {search_engine(engine).id};
  for (const char *f : {"bing", "wikipedia"})
    if (order[0] != f) order.push_back(f);
  const char *ua = "Mozilla/5.0 (X11; Linux x86_64; rv:128.0) Gecko/20100101 Firefox/128.0";
  std::vector<WebResult> all;
  for (auto &e : order) {
    if (!all.empty() && (e != "wikipedia" || all.size() >= 3)) continue;
    std::string url = e == "bing"         ? "https://www.bing.com/search?setlang=en&q=" + q
                      : e == "duckduckgo" ? "https://html.duckduckgo.com/html/?q=" + q
                      : e == "google"     ? "https://www.google.com/search?hl=en&q=" + q
                                          : "https://en.wikipedia.org/w/api.php?action=query&generator=search&gsrlimit=4&prop=extracts"
                                            "&exintro=1&explaintext=1&exchars=300&exlimit=4&format=json&formatversion=2&gsrsearch=" + q;
    auto r = relevant(parse_results(e, fetch(url, e == "wikipedia" ? "DAN/1.0 (desktop chat app)" : ua, pid)), tidy);
    if (cancel && *cancel) break;
    if (r.empty()) continue;
    if (all.empty()) used = e;
    for (auto &x : r) add(all, x.title, x.url, x.snippet);
  }
  if (all.empty()) error = "No web results came back. Check your connection or try another search engine.";
  return all;
}

std::string web_query(const std::string &text) {
  std::string t = trim(text), l = lower(t);
  if (t.size() > 300) return "";
  size_t skip = 0;
  for (const char *p : {"please ", "can you ", "could you ", "dan, ", "dan "})
    if (l.compare(skip, std::string(p).size(), p) == 0) skip += std::string(p).size();
  static const char *starts[] = {"search the web for ", "search the web ", "search the internet for ", "search the internet ",
                                 "search online for ", "search online ", "web search for ", "web search ", "search web for ",
                                 "search in brave for ", "search on brave for ", "search brave for ",
                                 "search in the browser for ", "search in my browser for ",
                                 "look up online ", "google ", "search for ", "look up "};
  for (const char *s : starts) {
    std::string k = s;
    if (l.compare(skip, k.size(), k) != 0) continue;
    std::string q = trim(t.substr(skip + k.size()));
    std::string lq = lower(q);
    bool online = false;
    for (const char *end : {" online", " on the web", " on the internet", " on google"}) {
      std::string e = end;
      size_t at = lq.find(e);
      if (at != std::string::npos && at + e.size() + 1 >= lq.size()) {
        q = trim(q.substr(0, at));
        online = true;
        break;
      }
    }
    if ((k == "search for " || k == "look up ") && !online) return "";
    if (k == "google " && (lq.rfind("is ", 0) == 0 || lq.rfind("was ", 0) == 0 || lq.rfind("has ", 0) == 0)) return "";
    while (!q.empty() && (q.back() == '?' || q.back() == '.' || q.back() == '!')) q.pop_back();
    return trim(q);
  }
  return "";
}
