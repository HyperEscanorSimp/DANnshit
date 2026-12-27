#pragma once
#include <map>
#include <string>
#include <vector>

struct ToolCall {
  std::string name;
  std::map<std::string, std::string> args;
  std::vector<std::string> order{};  // argument names as the model wrote them
};

struct Action {
  std::string tool;
  std::string summary;            // exactly what will happen, shown for confirmation
  std::vector<std::string> argv;  // program to run, empty for built-in file operations
  std::string a, b;               // resolved operands
  bool detach = false;            // launch and leave running
  std::string error;              // non-empty if the call cannot be run
  std::string c;                  // replacement text for edit_file
};

// The chat-only tool that proposes a change to an existing task.
inline constexpr const char *kEditTask = "edit_task";
// Tool definitions as an OpenAI-style JSON array. `task_tool` adds edit_task.
std::string tools_json(bool task_tool = false);
// Wraps the system prompt with the tool definitions for templates without tool support.
std::string with_tools(const std::string &system, bool task_tool = false);
// Extracts the first tool call from raw model output.
bool parse_tool_call(const std::string &raw, ToolCall &out);
// True if the output starts a tool call that is incomplete or malformed.
bool cut_off_tool_call(const std::string &raw);
// Removes reasoning and tool-call markup for display.
std::string visible_text(const std::string &raw, bool streaming);
Action plan_action(const ToolCall &call);
std::string write_summary(const std::string &path, const std::string &content, bool overwrite, bool make_dirs);
// True for write_file, append_file and edit_file.
bool writes_file(const std::string &tool);
// The confirmation text for a file write to `path`.
std::string file_write_summary(const Action &act, const std::string &path);
std::string run_action(const Action &act);
