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

// Chat-only tools that propose a change to an existing task or to the model in use.
inline constexpr const char *kEditTask = "edit_task";
inline constexpr const char *kSwitchModel = "switch_model";
inline constexpr const char *kClick = "click_screen";
inline constexpr const char *kSwitchVision = "switch_vision_model";
inline constexpr const char *kAddVisionType = "add_vision_type";
inline constexpr const char *kGetModel = "download_model";
inline constexpr const char *kSplit = "split_work";
inline constexpr const char *kPage = "use_page";
enum ChatTool { kPageToolOn = 64, kTaskToolOn = 1, kModelToolOn = 2, kClickToolOn = 4, kVisionToolOn = 8, kGetModelToolOn = 16, kSplitToolOn = 32 };
inline bool chat_only(const std::string &tool) {
  return tool == kEditTask || tool == kSwitchModel || tool == kClick || tool == kSwitchVision || tool == kAddVisionType || tool == kGetModel || tool == kSplit || tool == kPage;
}
// Tool definitions as an OpenAI-style JSON array. `chat_tools` adds ChatTool flags.
std::string tools_json(int chat_tools = 0);
// Only the definitions of the ChatTool flags in `chat_tools`, one per line.
std::string extra_tools_lines(int chat_tools);
// Wraps the system prompt with the tool definitions for templates without tool support.
std::string with_tools(const std::string &system, int chat_tools = 0);
// Extracts the first tool call from raw model output.
bool parse_tool_call(const std::string &raw, ToolCall &out);
// True if the output starts a tool call that is incomplete or malformed.
bool cut_off_tool_call(const std::string &raw);
// Removes reasoning and tool-call markup for display.
std::string visible_text(const std::string &raw, bool streaming);
// Drops a written-out ChatML turn marker and everything after it. A marker at the start is skipped.
std::string cut_turn_marker(const std::string &text);
Action plan_action(const ToolCall &call);
std::string write_summary(const std::string &path, const std::string &content, bool overwrite, bool make_dirs);
// True for write_file, append_file and edit_file.
bool writes_file(const std::string &tool);
// The confirmation text for a file write to `path`.
std::string file_write_summary(const Action &act, const std::string &path);
std::string run_action(const Action &act);
