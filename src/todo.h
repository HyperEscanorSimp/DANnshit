#pragma once
#include <string>
#include <vector>

struct TodoItem {
  int num = 0;
  std::string text;
  size_t line = 0;  // index into Plan::lines
  bool done = false;
};

// A plan file with a numbered to-do list and an optional change log at the bottom.
struct Plan {
  std::vector<std::string> lines;
  size_t log = 0;  // first line of the change log, or lines.size() if there is none
  std::vector<TodoItem> items;
  int max_num = 0;
  bool trailing_newline = true;

  const TodoItem *next() const;
  const TodoItem *find(int num) const;
  std::string text() const;
  std::string intro() const;  // text above the first item
  std::string listing(size_t max_bytes) const;
};

Plan parse_plan(const std::string &content);
// Adds a change log entry for a finished item.
void log_done(Plan &p, const TodoItem &item, const std::string &file, const std::string &when);

enum class TodoEdit { None, Applied, Rejected };
// Applies one NONE, ADD, CHANGE or REMOVE instruction to the to-do list. The change log is left untouched.
TodoEdit apply_todo_edit(Plan &p, const std::string &reply, std::string &message);
// Returns "" if `text` is an acceptable to-do item, or why it is not.
std::string check_todo_text(const std::string &text);

// Pulls the file contents out of a model reply, preferring a fenced code block.
std::string todo_output(const std::string &reply);
// Returns "" if the output is usable for `item`, or why it is not.
std::string check_todo_output(const std::string &out, const TodoItem &item);
std::string todo_filename(const TodoItem &item, const std::string &ext);
std::string guess_todo_ext(const std::string &folder, const std::string &hint);
std::string todo_language(const std::string &ext);
