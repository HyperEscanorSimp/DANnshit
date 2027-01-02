#pragma once

#include <memory>
#include <string>
#include <vector>

std::vector<std::string> overlay_lines(const std::string &text, size_t columns, size_t rows);

// A passive desktop window: mouse and keyboard input stay with the game.
class Overlay {
 public:
  enum Event { Talk = 1, Mute = 2, Text = 4 };
  Overlay();
  ~Overlay();
  std::string open();
  void close();
  bool active() const;
  std::string hotkey(Event event) const;
  const std::string &warning() const;
  int poll();
  int fd() const;
  void draw(const std::string &status, const std::string &reply, bool expanded, bool listening);

 private:
  struct Impl;
  std::unique_ptr<Impl> impl_;
};
