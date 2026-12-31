#pragma once

#include <string>
#include <vector>

// One slash command or subcommand shown by /help.
struct CommandHelp {
  const char *category;
  const char *name;     // primary command, including the leading slash
  const char *aliases;  // space-separated extra names, or ""
  const char *usage;    // how to type it
  const char *desc;     // one-line description
};

const CommandHelp *command_help();
int command_help_count();

// Categorized /help text built from the registry.
std::string help_text();

// True when name is a registered command or alias, such as "/help" or "/models".
bool command_known(const std::string &name);

// Top-level names and aliases, for Tab completion.
std::vector<std::string> command_names();
