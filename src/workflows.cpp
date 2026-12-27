#include "workflows.h"

#include "store.h"

#include <algorithm>
#include <cctype>
#include <cstdio>
#include <filesystem>
#include <fstream>
#include <sys/stat.h>

namespace fs = std::filesystem;
using std::string;

static bool good_name(const string &n) {
  if (n.empty() || n.size() > 32 || n[0] == '-') return false;
  for (unsigned char c : n)
    if (!std::isalnum(c) && c != '-' && c != '_') return false;
  return true;
}

std::vector<string> split_steps(const string &text) {
  std::vector<string> v;
  size_t a = 0;
  while (a <= text.size()) {
    size_t b = text.find(";;", a);
    string s = trim(text.substr(a, b == string::npos ? string::npos : b - a));
    if (!s.empty()) v.push_back(s);
    if (b == string::npos) break;
    a = b + 2;
  }
  return v;
}

string join_steps(const std::vector<string> &steps) {
  string o;
  for (auto &s : steps) o += (o.empty() ? "" : " ;; ") + s;
  return o;
}

string bad_step(const string &step) {
  string s = trim(step);
  if (s.empty()) return "A workflow step cannot be empty.";
  if (s.size() > 2000) return "That workflow step is too long.";
  for (unsigned char c : s)
    if (c < 0x20 || c == 0x7f) return "A workflow step has unsupported characters.";
  if (s[0] != '/') return "";
  string l = lower(s);
  size_t sp = l.find(' ');
  string cmd = l.substr(0, sp), arg = sp == string::npos ? "" : trim(l.substr(sp + 1));
  if (cmd == "/skill" || cmd == "/skills") {
    string sub = arg.substr(0, arg.find(' '));
    if (sub == "use" || sub == "auto" || sub == "none") return "";
  }
  for (const char *ok : {"/web", "/files", "/draw", "/image", "/video", "/sound", "/music", "/speak", "/upload", "/attach", "/split", "/click", "/rightclick",
                         "/doubleclick", "/save", "/copy", "/remember", "/find", "/memory", "/tasks"})
    if (cmd == ok) {
      string sub = arg.substr(0, arg.find(' '));
      if (cmd == "/files" && (sub == "add" || sub == "remove")) break;
      if (cmd == "/web" && (sub == "engine" || sub == "browser")) break;
      if ((cmd == "/draw" || cmd == "/image" || cmd == "/video" || cmd == "/sound" || cmd == "/music") && (sub == "download" || sub == "get" || sub == "use")) break;
      if (cmd == "/memory" && sub == "clear") break;
      return "";
    }
  return cmd + (arg.empty() ? "" : " " + arg.substr(0, arg.find(' '))) +
         " cannot be a workflow step. Use chat messages or commands such as /web, /files, /draw, /speak, /save and /split.";
}

void Workflows::load(const string &config_dir) {
  dir = config_dir + "/workflows";
  list.clear();
  std::error_code ec;
  for (fs::directory_iterator it(dir, ec), end; !ec && it != end; it.increment(ec)) {
    if (it->path().extension() != ".txt" || !it->is_regular_file(ec)) continue;
    Workflow w;
    w.name = it->path().stem().string();
    if (!good_name(w.name)) continue;
    std::ifstream f(it->path());
    string l;
    while (std::getline(f, l) && w.steps.size() < 20)
      if (!trim(l).empty() && bad_step(l).empty()) w.steps.push_back(trim(l));
    if (!w.steps.empty()) list.push_back(std::move(w));
  }
  std::sort(list.begin(), list.end(), [](const Workflow &a, const Workflow &b) { return a.name < b.name; });
}

Workflow *Workflows::find(const string &name) {
  string n = lower(trim(name));
  for (auto &w : list)
    if (w.name == n) return &w;
  return nullptr;
}

string Workflows::put(const string &name, const std::vector<string> &steps) {
  string n = lower(trim(name));
  if (!good_name(n)) return "Name the workflow with letters, digits, - or _.";
  for (const char *r : {"new", "edit", "add", "delete", "remove", "show", "list", "stop", "run", "build", "save", "cancel", "undo", "last"})
    if (n == r) return "Choose another workflow name.";
  if (steps.empty()) return "Give at least one step.";
  if (steps.size() > 20) return "A workflow can have at most 20 steps.";
  for (auto &s : steps) {
    string e = bad_step(s);
    if (!e.empty()) return e;
  }
  if (!find(n) && list.size() >= 50) return "You can keep at most 50 workflows.";
  std::error_code ec;
  fs::create_directories(dir, ec);
  string p = dir + "/" + n + ".txt";
  {
    std::ofstream f(p + ".tmp", std::ios::trunc);
    for (auto &s : steps) f << trim(s) << "\n";
  }
  chmod((p + ".tmp").c_str(), 0600);
  if (std::rename((p + ".tmp").c_str(), p.c_str()) != 0) return "Could not save the workflow.";
  load(fs::path(dir).parent_path().string());
  return "";
}

bool Workflows::remove(const string &name) {
  Workflow *w = find(name);
  if (!w) return false;
  std::remove((dir + "/" + w->name + ".txt").c_str());
  load(fs::path(dir).parent_path().string());
  return true;
}

string workflow_request(const string &text) {
  string l = lower(trim(text));
  while (!l.empty() && string(".!?").find(l.back()) != string::npos) l.pop_back();
  for (const char *p : {"please ", "can you ", "could you "})
    if (l.rfind(p, 0) == 0) l.erase(0, string(p).size());
  for (const char *p : {"run workflow ", "start workflow ", "run the workflow ", "start the workflow "})
    if (l.rfind(p, 0) == 0) {
      string n = trim(l.substr(string(p).size()));
      return good_name(n) ? n : "";
    }
  for (const char *p : {"run the ", "start the ", "run my ", "run ", "start "}) {
    string k = p, tail = " workflow";
    if (l.rfind(k, 0) == 0 && l.size() > k.size() + tail.size() && l.compare(l.size() - tail.size(), tail.size(), tail) == 0) {
      string n = trim(l.substr(k.size(), l.size() - k.size() - tail.size()));
      return good_name(n) ? n : "";
    }
  }
  return "";
}
