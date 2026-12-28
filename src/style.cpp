#include "style.h"

#include "models.h"
#include "store.h"

#include <algorithm>
#include <cctype>
#include <cstdio>
#include <cstdlib>
#include <fstream>
#include <sstream>

using std::string;

static string squash(const string &s) {
  string o;
  for (unsigned char c : s)
    if (std::isalnum(c)) o += (char)std::tolower(c);
  return o;
}

static const struct { const char *name; uint32_t c; } kNames[] = {
    {"black", 0x000000}, {"white", 0xFFFFFF}, {"red", 0xFF0000}, {"green", 0x00FF00}, {"lime", 0x00FF00},
    {"blue", 0x0000FF}, {"yellow", 0xFFFF00}, {"cyan", 0x00FFFF}, {"aqua", 0x00FFFF}, {"magenta", 0xFF00FF},
    {"fuchsia", 0xFF00FF}, {"orange", 0xFFA500}, {"pink", 0xFFC0CB}, {"purple", 0xA020F0}, {"violet", 0xEE82EE},
    {"gray", 0x808080}, {"grey", 0x808080}, {"silver", 0xC0C0C0}, {"gold", 0xFFD700}, {"brown", 0xA52A2A},
    {"navy", 0x000080}, {"teal", 0x008080}, {"olive", 0x808000}, {"maroon", 0x800000}, {"amber", 0xFFBF00},
    {"coral", 0xFF7F50}, {"crimson", 0xDC143C}, {"indigo", 0x4B0082}, {"turquoise", 0x40E0D0}, {"beige", 0xF5F5DC},
    {"ivory", 0xFFFFF0}, {"lavender", 0xE6E6FA}, {"salmon", 0xFA8072}, {"skyblue", 0x87CEEB}, {"lightblue", 0xADD8E6},
    {"darkblue", 0x00008B}, {"lightgreen", 0x90EE90}, {"darkgreen", 0x006400}, {"darkred", 0x8B0000},
    {"lightgray", 0xD3D3D3}, {"lightgrey", 0xD3D3D3}, {"darkgray", 0x404040}, {"darkgrey", 0x404040},
    {"hotpink", 0xFF69B4}, {"khaki", 0xF0E68C}, {"tan", 0xD2B48C}, {"mint", 0x98FF98}, {"matrix", 0x30FF60},
};

static bool named(const string &s, uint32_t &out) {
  string k = squash(s);
  if (k.empty()) return false;
  for (auto &n : kNames)
    if (k == n.name) return out = n.c, true;
  for (const char *f : {"/usr/share/X11/rgb.txt", "/etc/X11/rgb.txt"}) {
    std::ifstream in(f);
    string line;
    while (std::getline(in, line)) {
      int r, g, b, used = 0;
      if (std::sscanf(line.c_str(), "%d %d %d %n", &r, &g, &b, &used) == 3 && used && squash(line.substr(used)) == k)
        return out = (uint32_t)(r << 16 | g << 8 | b), true;
    }
  }
  return false;
}

static bool hex(string s, uint32_t &out) {
  bool marked = false;
  if (s.rfind("#", 0) == 0) s.erase(0, 1), marked = true;
  else if (s.rfind("0x", 0) == 0) s.erase(0, 2), marked = true;
  if (s.empty() || s.find_first_not_of("0123456789abcdef") != string::npos) return false;
  if (s.size() == 3 && marked) s = {s[0], s[0], s[1], s[1], s[2], s[2]};
  if (s.size() != 6) return false;
  out = (uint32_t)std::strtoul(s.c_str(), nullptr, 16);
  return true;
}

static bool rgb(string s, uint32_t &out) {
  if (s.rfind("rgb", 0) == 0) s.erase(0, 3);
  for (char &c : s)
    if (c == ',' || c == '(' || c == ')' || c == '/') c = ' ';
  std::istringstream in(s);
  int v[3];
  string w;
  for (int i = 0; i < 3; i++) {
    if (!(in >> w) || w.size() > 3 || w.find_first_not_of("0123456789") != string::npos) return false;
    v[i] = std::atoi(w.c_str());
    if (v[i] > 255) return false;
  }
  if (in >> w) return false;
  out = (uint32_t)(v[0] << 16 | v[1] << 8 | v[2]);
  return true;
}

bool parse_color(const string &text, uint32_t &out) {
  string s = lower(trim(text));
  if (s.empty()) return false;
  return named(s, out) || hex(s, out) || rgb(s, out);
}

string color_hex(uint32_t c) {
  char b[8];
  std::snprintf(b, sizeof b, "#%06X", c & 0xFFFFFF);
  return b;
}

static uint32_t blend(uint32_t a, uint32_t b, int k) {  // k/256 of b
  uint32_t o = 0;
  for (int sh = 0; sh <= 16; sh += 8) {
    int x = (a >> sh) & 255, y = (b >> sh) & 255;
    o |= (uint32_t)(x + (y - x) * k / 256) << sh;
  }
  return o;
}

static int luma(uint32_t c) { return (int)(((c >> 16) & 255) * 3 + ((c >> 8) & 255) * 6 + (c & 255)) / 10; }

uint32_t theme_color(uint32_t o, uint32_t fg, uint32_t bg) {
  if (fg == 0x30FF60 && bg == 0) return o;
  // Paler shades lean away from the background so the roles stay distinct.
  uint32_t away = luma(fg) >= luma(bg) ? 0xFFFFFF : 0x000000;
  switch (o) {
    case 0x30FF60: return fg;
    case 0xA8F0C0: return blend(fg, away, 110);
    case 0xC8D860:
      if (fg == 0x30FF60 && luma(bg) < 80) return o;
      return blend(blend(fg, away, 50), 0xFFB030, 80);
    case 0x60D8B0: return blend(blend(fg, away, 40), bg, 30);
    case 0x80FFA0: return blend(fg, away, 60);
  }
  int g = (o >> 8) & 255;
  return blend(bg, fg, g + (g >> 7));
}

static std::vector<string> families(const string &pattern) {
  std::vector<string> v;
  string fc = find_program("fc-list"), out;
  if (fc.empty() || capture({fc, "-f", "%{family[0]}\n", pattern}, out) != 0) return v;
  std::istringstream in(out);
  string l;
  while (std::getline(in, l))
    if (!l.empty()) v.push_back(l);
  std::sort(v.begin(), v.end());
  v.erase(std::unique(v.begin(), v.end()), v.end());
  return v;
}

std::vector<string> mono_fonts() {
  std::vector<string> v;
  for (auto &f : families(":spacing=mono:lang=en"))
    if (lower(f).find("emoji") == string::npos) v.push_back(f);
  return v;
}

string find_named_font(const string &name, string &family) {
  string n = trim(name);
  if (n.size() > 1 && (n[0] == '"' || n[0] == '\'') && n.back() == n[0]) n = n.substr(1, n.size() - 2);
  if (n.empty()) return "";
#ifdef _WIN32
  if (n.find('\\') != string::npos) n = dan_user_path(n);
#endif
  if (n.find('/') != string::npos || n[0] == '~') {
    string p = expand_path(n);
    if (!file_exists(p)) return "";
    family = base_name(p);
    return p;
  }
  string l = lower(n), weight;
  for (const char *w : {" bold", " regular", " light"}) {
    string s = w;
    if (l.size() > s.size() && l.compare(l.size() - s.size(), s.size(), s) == 0) {
      weight = s.substr(1);
      l.resize(l.size() - s.size());
      break;
    }
  }
  string key = squash(l), best;
  if (key.empty()) return "";
  for (auto &f : families(":lang=en")) {
    string k = squash(f);
    if (k == key) {
      best = f;
      break;
    }
    if (k.find(key) != string::npos && (best.empty() || f.size() < best.size())) best = f;
  }
  if (best.empty()) return "";
  string pat;
  for (char c : best) {
    if (c == '-' || c == ':' || c == ',' || c == '\\') pat += '\\';
    pat += c;
  }
  string fc = find_program("fc-match"), out;
  if (fc.empty() || capture({fc, "-f", "%{file}", pat + ":" + (weight.empty() ? "bold" : weight)}, out) != 0 || !file_exists(out))
    return "";
  family = best;
  return out;
}

// ---------- Themes ----------

const std::vector<string> kThemeFonts = {"mono", "sans", "serif", "pixel", "italic", "light", "heavy"};
const std::vector<string> kThemeShapes = {"rounded", "square", "pill", "bevel", "pixel", "double"};
const std::vector<string> kThemePatterns = {"rain", "none", "stars", "dots", "grid", "stripes", "checker", "bricks", "waves",
                                            "clouds", "bubbles", "hearts", "snow", "leaves", "sparkles", "scanlines", "confetti", "flames"};
const std::vector<string> kThemeDecors = {"none", "frame", "corners", "ground", "blocks", "hills", "mountains", "city", "bunting", "vines"};

static bool one_of(const std::vector<string> &v, const string &s) { return std::find(v.begin(), v.end(), s) != v.end(); }

static string clean_name(const string &s) {
  string o;
  for (unsigned char c : s)
    if (c >= 32 && c != '|' && c != '=' && c != 127) o += (char)c;
  return trim(o.substr(0, 40));
}

string theme_text(const Theme &t) {
  if (!t.on()) return "";
  return clean_name(t.name) + "|" + color_hex(t.fg) + "|" + color_hex(t.bg) + "|" + color_hex(t.accent) + "|" + color_hex(t.accent2) + "|" +
         t.font + "|" + t.shape + "|" + t.pattern + "|" + t.decor + "|" + (t.shadow ? "1" : "0");
}

void fix_theme(Theme &t) {
  t.name = clean_name(t.name);
  if (t.name.empty()) t.name = "Custom";
  if (!one_of(kThemeFonts, t.font)) t.font = "mono";
  if (!one_of(kThemeShapes, t.shape)) t.shape = "rounded";
  if (!one_of(kThemePatterns, t.pattern)) t.pattern = "dots";
  if (!one_of(kThemeDecors, t.decor)) t.decor = "none";
  int lb = luma(t.bg);
  uint32_t far = lb < 128 ? 0xFFFFFF : 0x000000;
  for (int i = 0; i < 8 && std::abs(luma(t.fg) - lb) < 120; i++) t.fg = blend(t.fg, far, 80);
  auto dist = [&](uint32_t c) {
    int d = 0;
    for (int sh = 0; sh <= 16; sh += 8) d += std::abs((int)((c >> sh) & 255) - (int)((t.bg >> sh) & 255));
    return d;
  };
  for (uint32_t *a : {&t.accent, &t.accent2})
    for (int i = 0; i < 6 && dist(*a) < 180; i++) *a = blend(*a, far, 60);
}

Theme parse_theme(const string &text) {
  Theme t;
  std::vector<string> f;
  std::istringstream in(text);
  string s;
  while (std::getline(in, s, '|')) f.push_back(s);
  if (f.size() != 10 || f[0].empty()) return t;
  t.name = f[0];
  parse_color(f[1], t.fg), parse_color(f[2], t.bg), parse_color(f[3], t.accent), parse_color(f[4], t.accent2);
  t.font = f[5], t.shape = f[6], t.pattern = f[7], t.decor = f[8], t.shadow = f[9] == "1";
  fix_theme(t);
  return t;
}

string theme_request(const string &text) {
  string t = trim(text);
  if (t.empty() || t.size() > 120 || t.find('\n') != string::npos) return "";
  while (!t.empty() && (t.back() == '.' || t.back() == '!' || t.back() == '?')) t.pop_back();
  string l = lower(t);
  for (const char *p : {"please ", "can you ", "could you ", "hey dan, ", "dan, ", "hey "})
    if (l.rfind(p, 0) == 0) t = trim(t.substr(string(p).size())), l = lower(t);
  if (l.size() > 7 && l.compare(l.size() - 7, 7, " please") == 0) t.resize(t.size() - 7), l.resize(l.size() - 7);
  for (const char *s : {"revert the theme", "revert theme", "revert the style", "revert the look", "undo the theme", "undo the style",
                        "go back to the previous theme", "go back to the last theme", "previous theme", "restore the previous look",
                        "change the theme back", "revert my theme", "undo that theme"})
    if (l == s) return "\x01revert";
  for (const char *s : {"reset the theme", "reset theme", "reset the style", "reset style", "default theme", "use the default theme",
                        "go back to the default theme", "go back to the default look", "restore the default look", "restore the default theme",
                        "back to the default theme", "reset the look"})
    if (l == s) return "\x01" "default";
  auto strip_end = [&](std::initializer_list<const char *> ends) {
    for (const char *e : ends) {
      string k = e;
      if (l.size() > k.size() && l.compare(l.size() - k.size(), k.size(), k) == 0) {
        t.resize(t.size() - k.size()), l.resize(l.size() - k.size());
        return true;
      }
    }
    return false;
  };
  auto after = [&](std::initializer_list<const char *> starts) -> string {
    for (const char *s : starts) {
      size_t n = string(s).size();
      if (l.size() > n && l.compare(0, n, s) == 0) return trim(t.substr(n));
    }
    return "";
  };
  auto tidy = [](string r) {
    string lr = lower(r);
    for (const char *p : {"a ", "an ", "the "})
      if (lr.rfind(p, 0) == 0) {
        r = r.substr(string(p).size());
        break;
      }
    lr = lower(r);
    for (const char *e : {" themed", "-themed", " theme", " style", " styled", " look", " aesthetic"}) {
      string k = e;
      if (lr.size() > k.size() && lr.compare(lr.size() - k.size(), k.size(), k) == 0) {
        r.resize(r.size() - k.size());
        break;
      }
    }
    return trim(r);
  };
  string r = after({"restyle dan as ", "restyle dan to ", "restyle dan ", "restyle the app as ", "restyle the app ", "restyle it as ",
                    "restyle it ", "restyle yourself as ", "restyle yourself ", "restyle as ", "restyle to ", "theme dan as ",
                    "change the theme to ", "set the theme to ", "switch the theme to ", "change theme to ", "set theme to ",
                    "change your theme to ", "change dan's theme to ", "change the app theme to ", "change the look to ",
                    "change the style to ", "make dan look like ", "make the app look like ", "make yourself look like ",
                    "make this app look like ", "make the ui look like ", "make the interface look like ", "style dan as ",
                    "style the app as ", "decorate dan as ", "decorate dan with ", "decorate the app with ", "decorate the app as ",
                    "redesign dan as ", "redesign the app as "});
  if (!r.empty()) return tidy(r);
  string saved = t;
  if (strip_end({" themed", "-themed", " theme", " styled", " style", " aesthetic", " look"})) {
    r = after({"make it ", "make dan ", "make the app ", "make this ", "make yourself ", "make everything ", "make the ui ",
               "make the interface ", "give it ", "give dan ", "give the app ", "give yourself ", "give me ", "use ", "apply ",
               "switch to ", "turn it into ", "turn dan into ", "turn the app into ", "i want ", "set "});
    if (!r.empty()) {
      string lr = lower(r);
      if (lr.find(" my ") != string::npos || lr.find("this file") != string::npos || lr.find("writing") != string::npos) return "";
      bool app = l.find("dan") != string::npos || l.find("the app") != string::npos || l.find("yourself") != string::npos ||
                 l.find("the ui") != string::npos || l.find("the interface") != string::npos || l.find("everything") != string::npos;
      if (!app) {
        string ls = lower(saved);
        if (ls.find("theme") == string::npos) return "";
      }
      return tidy(r);
    }
    t = saved, l = lower(t);
  }
  r = after({"give it a theme of ", "give dan a theme of ", "theme it ", "theme dan ", "theme the app "});
  return r.empty() ? "" : tidy(r);
}

static Theme mk(const char *name, uint32_t fg, uint32_t bg, uint32_t a, uint32_t b, const char *font, const char *shape,
                const char *pattern, const char *decor, bool shadow = false) {
  Theme t;
  t.name = name, t.fg = fg, t.bg = bg, t.accent = a, t.accent2 = b, t.font = font, t.shape = shape, t.pattern = pattern, t.decor = decor,
  t.shadow = shadow;
  fix_theme(t);
  return t;
}

Theme known_theme(const string &what) {
  string w = " " + lower(what) + " ";
  for (char &c : w)
    if (!std::isalnum((unsigned char)c)) c = ' ';
  auto has = [&](std::initializer_list<const char *> ks) {
    for (const char *k : ks)
      if (w.find(string(" ") + k + " ") != string::npos) return true;
    return false;
  };
  if (has({"mario", "nintendo", "super mario"})) return mk("Mario", 0xFFFFFF, 0x2F55C8, 0xE52521, 0xFBD000, "pixel", "pixel", "clouds", "blocks", true);
  if (has({"minecraft"})) return mk("Minecraft", 0xF0F0F0, 0x3B2A1C, 0x5DA130, 0x8B8B8B, "pixel", "square", "checker", "ground", true);
  if (has({"space", "galaxy", "cosmic", "star wars", "sci fi", "scifi", "astronaut"})) return mk("Space", 0xDDE6FF, 0x070A1E, 0x7C5CFF, 0x4FD1FF, "sans", "bevel", "stars", "frame");
  if (has({"ocean", "sea", "underwater", "beach", "aquatic"})) return mk("Ocean", 0xE6FBFF, 0x06425E, 0x2EC4D6, 0xFFD27A, "sans", "pill", "bubbles", "none");
  if (has({"forest", "nature", "jungle", "garden"})) return mk("Forest", 0xEAF7D8, 0x17301C, 0x7BC043, 0xC08A4A, "serif", "rounded", "leaves", "vines");
  if (has({"christmas", "xmas", "holiday"})) return mk("Christmas", 0xFFF4E6, 0x0F3B24, 0xD62839, 0xF4C430, "serif", "rounded", "snow", "bunting");
  if (has({"winter", "snow", "snowy", "frozen"})) return mk("Winter", 0x12304A, 0xE4F1FA, 0x3D8FD1, 0x8FB8DE, "light", "pill", "snow", "mountains");
  if (has({"halloween", "spooky", "horror"})) return mk("Halloween", 0xFFB347, 0x1A0F24, 0xFF7518, 0x8E44AD, "heavy", "bevel", "stars", "corners");
  if (has({"valentine", "love", "romantic", "cute", "kawaii"})) return mk("Cute", 0x5A1A3A, 0xFFE3EE, 0xFF5C8D, 0xB388FF, "sans", "pill", "hearts", "bunting");
  if (has({"cyberpunk", "synthwave", "vaporwave", "neon", "retrowave"})) return mk("Neon", 0xF5E9FF, 0x12061F, 0xFF2A9D, 0x00E5FF, "heavy", "bevel", "grid", "city");
  if (has({"retro", "arcade", "8 bit", "8bit", "pixel", "gameboy", "game boy"})) return mk("Arcade", 0xFFF6D5, 0x1B1B2F, 0xFF4F5E, 0x3DDCFF, "pixel", "pixel", "scanlines", "frame", true);
  if (has({"fire", "lava", "volcano", "flame"})) return mk("Fire", 0xFFE8C2, 0x2A0B05, 0xFF5A1F, 0xFFC23D, "heavy", "bevel", "flames", "none");
  if (has({"sunset", "desert", "western"})) return mk("Sunset", 0xFFF1DC, 0x5A2440, 0xFF8C42, 0xFFD166, "serif", "rounded", "stripes", "mountains");
  if (has({"paper", "book", "library", "vintage", "newspaper"})) return mk("Paper", 0x2B2118, 0xF4ECD8, 0x8C4A2F, 0x3F6E5A, "serif", "double", "none", "corners");
  if (has({"minimal", "minimalist", "clean", "modern", "light"})) return mk("Minimal", 0x1F2328, 0xF7F7F5, 0x2F6FEB, 0x8A94A6, "light", "rounded", "none", "none");
  if (has({"party", "birthday", "celebration"})) return mk("Party", 0xFFFFFF, 0x2A1B4A, 0xFF5FA2, 0xFFD23F, "heavy", "pill", "confetti", "bunting");
  if (has({"matrix", "hacker", "terminal"})) return mk("Matrix", 0x30FF60, 0x000000, 0x30FF60, 0xC8D860, "mono", "rounded", "rain", "none");
  if (has({"medieval", "castle", "fantasy", "knight", "zelda"})) return mk("Fantasy", 0xF3E6C4, 0x2A2433, 0xD4A537, 0x6FA36F, "serif", "double", "bricks", "frame");
  if (has({"city", "urban", "night city"})) return mk("City", 0xE8EEF8, 0x141B2D, 0xF2B134, 0x5C8DFF, "sans", "square", "stars", "city");
  return Theme();
}

Theme guess_theme(const string &what) {
  Theme k = known_theme(what);
  if (k.on()) return k;
  uint32_t h = 2166136261u;
  for (unsigned char c : lower(what)) h = (h ^ c) * 16777619u;
  static const uint32_t pal[][4] = {{0xF2F2F2, 0x1D2433, 0xE4572E, 0xF3A712}, {0xEAF4FF, 0x102A43, 0x3FA7D6, 0xF6AE2D},
                                    {0xFFF0F5, 0x2D1B3D, 0xE85D9A, 0x59D2C0}, {0x1E2A22, 0xEEF6EC, 0x2E8B57, 0xD9822B},
                                    {0xFFF8E7, 0x3B2416, 0xE09F3E, 0x9E2A2B}, {0xF0FFF4, 0x0F2B26, 0x2EC4B6, 0xFFBF69}};
  const uint32_t *p = pal[h % 6];
  Theme t = mk(what.c_str(), p[0], p[1], p[2], p[3], kThemeFonts[(h >> 4) % kThemeFonts.size()].c_str(),
               kThemeShapes[(h >> 8) % kThemeShapes.size()].c_str(), kThemePatterns[2 + (h >> 12) % (kThemePatterns.size() - 2)].c_str(),
               kThemeDecors[1 + (h >> 16) % (kThemeDecors.size() - 1)].c_str());
  std::istringstream in(lower(what));
  string wd;
  uint32_t c;
  while (in >> wd)
    if (named(wd, c)) {
      t.accent = c;
      t.bg = blend(c, 0x000000, 190);
      t.fg = 0xFFFFFF;
      break;
    }
  fix_theme(t);
  return t;
}

static string list_of(const std::vector<string> &v) {
  string o;
  for (auto &s : v) o += (o.empty() ? "" : ", ") + s;
  return o;
}

string theme_prompt() {
  return "You design visual themes for a chat app. Reply with exactly these lines and nothing else:\n"
         "name: <short theme name>\nbackground: <#RRGGBB>\ntext: <#RRGGBB>\naccent: <#RRGGBB>\naccent2: <#RRGGBB>\n"
         "font: <one of " + list_of(kThemeFonts) + ">\nshape: <one of " + list_of(kThemeShapes) + ">\npattern: <one of " +
         list_of(kThemePatterns) + ">\ndecoration: <one of " + list_of(kThemeDecors) + ">\nshadow: <yes or no>\n"
         "Pick colors and styles that match the requested theme. Text must contrast strongly with the background.";
}

Theme read_theme_reply(const string &reply, Theme t) {
  std::istringstream in(reply);
  string line;
  while (std::getline(in, line)) {
    for (char &c : line)
      if (c == '*' || c == '`' || c == '"') c = ' ';
    size_t at = line.find(':');
    if (at == string::npos) continue;
    string k = lower(trim(line.substr(0, at))), v = trim(line.substr(at + 1));
    while (!k.empty() && (k[0] == '-' || k[0] == ' ')) k.erase(0, 1);
    string lv = lower(v);
    auto pick = [&](const std::vector<string> &opts, string &dst) {
      string first = lv.substr(0, lv.find_first_of(" ,.;("));
      if (one_of(opts, first)) dst = first;
    };
    auto col = [&](uint32_t &dst) {
      size_t hsh = lv.find('#');
      string c = hsh != string::npos ? lv.substr(hsh, 7) : lv.substr(0, lv.find_first_of(" ,.;("));
      parse_color(c, dst);
    };
    if (k == "name" && !v.empty()) t.name = v;
    else if (k == "background") col(t.bg);
    else if (k == "text" || k == "foreground") col(t.fg);
    else if (k == "accent") col(t.accent);
    else if (k == "accent2") col(t.accent2);
    else if (k == "font") pick(kThemeFonts, t.font);
    else if (k == "shape") pick(kThemeShapes, t.shape);
    else if (k == "pattern") pick(kThemePatterns, t.pattern);
    else if (k == "decoration" || k == "decor") pick(kThemeDecors, t.decor);
    else if (k == "shadow") t.shadow = lv.rfind("yes", 0) == 0 || lv.rfind("true", 0) == 0;
  }
  fix_theme(t);
  return t;
}

string theme_font(const string &kind) {
  string fc = find_program("fc-match"), out;
  if (fc.empty() || kind == "mono" || kind == "pixel") return "";
  const char *pat = kind == "serif" ? "serif:bold" : kind == "italic" ? "serif:italic:bold" : kind == "light" ? "sans-serif:light"
                    : kind == "heavy" ? "sans-serif:black" : "sans-serif:bold";
  if (capture({fc, "-f", "%{file}", string(pat) + ":lang=en"}, out) != 0 || !file_exists(out)) return "";
  return out;
}
