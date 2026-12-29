#pragma once
#include "store.h"

#include <memory>
#include <string>
#include <vector>

struct PromptPart {
  std::string text;
  bool input;  // true when the text came from the conversation
};

// Names of the built-in prompt formats accepted by ChatTemplate.
extern const std::vector<std::string> kFormats;
// Guesses a legacy prompt format from a model file name; "" if unknown.
std::string guess_format(const std::string &filename);
// Picks a prompt format for a model without a chat template. `names` are its file name and any names in its metadata.
std::string pick_format(const std::vector<std::string> &names, bool has_chatml_tokens);

// Ends a reply at a stop string, even when it arrives in pieces. ChatML turn markers always count as stops,
// because a model that lacks those tokens can write them out as ordinary text.
class StopFilter {
 public:
  explicit StopFilter(std::vector<std::string> stops);
  // Adds generated text and returns the part that is safe to show.
  std::string feed(const std::string &piece);
  bool stopped() const { return stopped_; }
  // The text still held back when the reply ends, without an unfinished turn marker.
  std::string rest() const;

 private:
  std::vector<std::string> stops_;
  std::string held_;
  bool stopped_ = false;
};

// Renders prompts with the chat template stored in the GGUF model,
// or with a built-in format when one is chosen or the file has none.
class ChatTemplate {
 public:
  ChatTemplate(const std::string &src, const std::string &tool_src, const std::string &bos, const std::string &eos,
               const std::string &format = "");
  ~ChatTemplate();
  const std::string &format() const { return format_; }
  const std::vector<std::string> &stops() const { return stops_; }
  std::vector<PromptPart> render(const std::string &system, const std::vector<const Message *> &turns, bool tools,
                                 bool think, int chat_tools = 0);
  // The ChatTool definitions in `chat_tools` as text to add to the latest request, so the system prompt and
  // earlier turns stay the same. "" when this template needs them listed with the other tools.
  std::string late_tools(int chat_tools) const;

 private:
  struct Impl;
  std::unique_ptr<Impl> impl_;
  std::string format_;
  std::vector<std::string> stops_;
};
