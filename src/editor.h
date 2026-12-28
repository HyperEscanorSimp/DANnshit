#pragma once
#include <string>
#include <vector>

// A plain text buffer with a cursor and selection.
struct Editor {
  std::string path, text, saved;
  bool crlf = false;
  size_t cur = 0, anchor = 0;
  std::vector<std::pair<std::string, size_t>> undo, redo;

  bool open(const std::string &file, std::string &error);
  // Writes the buffer to `path`. Returns "" or an error.
  std::string save();
  bool modified() const { return text != saved; }
  bool selected() const { return cur != anchor; }
  size_t from() const { return cur < anchor ? cur : anchor; }
  size_t to() const { return cur < anchor ? anchor : cur; }
  std::string selection() const { return text.substr(from(), to() - from()); }
  void move(size_t at, bool extend);
  void replace(size_t a, size_t b, const std::string &s);
  void insert(const std::string &s) { replace(from(), to(), s); }
  void newline();
  void indent();
  void backspace();
  void erase_next();
  bool step_back();
  bool step_fwd();
  size_t line_start(size_t at) const;
  size_t line_end(size_t at) const;
  int line_of(size_t at) const;
  size_t line_at(int n) const;
  int lines() const { return line_of(text.size()) + 1; }
  // Display column of `at` on its line, with tabs expanded.
  int col_of(size_t at) const;
  size_t at_col(size_t start, int col) const;
  void vertical(int n, bool extend);
};

// The prompt asking the model to rewrite `section`.
std::string code_prompt(const std::string &file, const std::string &before, const std::string &section, const std::string &after,
                        const std::string &ask);
// The replacement code in a model's reply, keeping the original's surrounding whitespace.
std::string code_reply(const std::string &reply, const std::string &original);
// The file named by a plain-text request to edit code, or "".
std::string code_request(const std::string &text);
