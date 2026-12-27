#pragma once
#include <string>
#include <vector>

struct Workflow {
  std::string name;
  std::vector<std::string> steps;  // chat messages or slash commands, run in order
};

struct Workflows {
  std::string dir;
  std::vector<Workflow> list;

  void load(const std::string &config_dir);
  Workflow *find(const std::string &name);
  // Creates or replaces a workflow. Returns "" or an error.
  std::string put(const std::string &name, const std::vector<std::string> &steps);
  bool remove(const std::string &name);
};

// Splits "a ;; b ;; c" into steps.
std::vector<std::string> split_steps(const std::string &text);
std::string join_steps(const std::vector<std::string> &steps);
// Why a step cannot be part of a workflow, or "".
std::string bad_step(const std::string &step);
// The workflow named in "run the <name> workflow", or "".
std::string workflow_request(const std::string &text);
