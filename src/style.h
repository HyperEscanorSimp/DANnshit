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
