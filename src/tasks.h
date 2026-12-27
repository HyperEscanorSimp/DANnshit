#pragma once
#include "tools.h"

#include <ctime>
#include <string>
#include <vector>

struct Task {
  int id = 0;
  int every = 0;    // interval in seconds, or 0 for a daily time
  int at = -1;      // minutes after midnight for daily tasks; -1 with every == 0 runs once
  bool paused = false;
  time_t next = 0;
  std::string prompt;
  std::string progress;  // file this task keeps updated
  bool progress_pinned = false;
  std::vector<std::string> approved;  // action keys allowed to run unattended
  std::string todo_plan, todo_dir, todo_ext;  // to-do mode: plan file, output folder and extension
  bool todo_edit = true;
  int failures = 0;  // consecutive failed runs
};

struct Queued {
  int task = 0;
  ToolCall call;
};

struct Tasks {
  std::string dir;
  std::vector<Task> list;
  std::vector<Queued> queue;

  void load(const std::string &data_dir);
  void save();
  Task *find(int id);
  // spec is "every 30m <prompt>", "at 09:00 <prompt>" or "now <prompt>". Returns the new id or 0 with error.
  int add(const std::string &spec, time_t now, std::string &error);
  // Changes a task's prompt or schedule. Returns "" or an error.
  std::string edit(int id, const std::string &spec, time_t now);
  void set_prompt(Task &t, const std::string &prompt);
  // Checks an edit_task call and describes the change. Nothing changes until apply_edit.
  Action plan_edit(const ToolCall &call);
  // Applies a change from plan_edit. Returns the result, or "Error: ...".
  std::string apply_edit(const Action &act, time_t now);
  // The task list shown to the model when the user talks about tasks.
  std::string listing() const;
  Task *due(time_t now);
  void advance(Task &t, time_t now);
  void remove(int id);
  void enqueue(int id, const ToolCall &call);
  void log(int id, const std::string &text);
  std::string results(int id, int count);
  // What every task did since `since`, or "" if none ran.
  std::string summary(time_t since);
};

std::string describe(const Task &t);
// Whether a chat message is about the user's tasks.
bool about_tasks(const std::string &text, const std::vector<Task> &list);
// Whether a chat message asks for a change.
bool asks_change(const std::string &text);
std::string action_key(const Action &a);
bool is_approved(const Task &t, const Action &a);

// Actions an operation has already performed, so a resumed operation does not repeat them.
struct DoneActions {
  struct Entry {
    std::string call, action, result;
  };
  std::vector<Entry> list;
  void add(const ToolCall &call, const Action &act, const std::string &result);
  // The earlier result of the same action, or nullptr.
  const std::string *find(const ToolCall &call, const Action &act) const;
};
// Returns the end of a progress file, or "" if it cannot be read.
std::string read_progress(const std::string &path, size_t max_bytes);
