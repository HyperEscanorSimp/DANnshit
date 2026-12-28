#pragma once
#include <cstdint>
#include <string>
#include <vector>

// Reads a color name, hex code or RGB triple. Returns false if it is none of these.
bool parse_color(const std::string &text, uint32_t &out);
std::string color_hex(uint32_t c);
// Maps a color of the default green-on-black palette onto a new foreground and background.
uint32_t theme_color(uint32_t original, uint32_t fg, uint32_t bg);
// Finds an installed font by family name or file path. Returns "" if none matches.
std::string find_named_font(const std::string &name, std::string &family);
// Installed monospace font families.
std::vector<std::string> mono_fonts();

// A creative restyle of DAN. Empty name means the plain look.
struct Theme {
  std::string name;
  uint32_t fg = 0x30FF60, bg = 0, accent = 0x30FF60, accent2 = 0xC8D860;
  std::string font = "mono", shape = "rounded", pattern = "rain", decor = "none";
  bool shadow = false;
  bool on() const { return !name.empty(); }
};

extern const std::vector<std::string> kThemeFonts, kThemeShapes, kThemePatterns, kThemeDecors;
std::string theme_text(const Theme &t);
Theme parse_theme(const std::string &text);
// The theme a chat message asks for, or "". "\x01revert" and "\x01default" ask to go back.
std::string theme_request(const std::string &text);
// A built-in theme for `what`, or an empty theme.
Theme known_theme(const std::string &what);
// A theme guessed from words in `what`.
Theme guess_theme(const std::string &what);
// The prompt asking a model to design a theme.
std::string theme_prompt();
// Reads a model's theme design over `base`.
Theme read_theme_reply(const std::string &reply, Theme base);
// Keeps text readable on its background.
void fix_theme(Theme &t);
// An installed font file for a theme font kind.
std::string theme_font(const std::string &kind);
