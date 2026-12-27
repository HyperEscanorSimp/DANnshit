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
                                 bool think, bool task_tool = false);

 private:
  struct Impl;
  std::unique_ptr<Impl> impl_;
  std::string format_;
  std::vector<std::string> stops_;
};
