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
