#include "commands.h"

#include <cstdio>
#include <fstream>
#include <regex>
#include <set>
#include <sstream>
#include <string>

#ifndef DAN_SRC
#define DAN_SRC "."
#endif

static int failures = 0;
#define CHECK(c)                                                                 \
  do {                                                                           \
    if (!(c)) {                                                                  \
      std::fprintf(stderr, "%s:%d: CHECK(%s) failed\n", __FILE__, __LINE__, #c); \
      failures++;                                                                \
    }                                                                            \
  } while (0)

static std::string read_file(const std::string &path) {
  std::ifstream f(path);
  std::stringstream ss;
  ss << f.rdbuf();
  return ss.str();
}

static bool has(const std::string &s, const std::string &sub) { return s.find(sub) != std::string::npos; }

static std::string slice(const std::string &s, const std::string &start, const std::string &end) {
  size_t a = s.find(start);
  if (a == std::string::npos) return "";
  size_t b = s.find(end, a + start.size());
  return b == std::string::npos ? s.substr(a) : s.substr(a, b - a);
}

int main() {
  const std::string help = help_text();
  CHECK(!help.empty());
  CHECK(command_help_count() > 0);

  std::set<std::string> cats;
  for (int i = 0; i < command_help_count(); i++) {
    const CommandHelp &c = command_help()[i];
    CHECK(c.category && *c.category);
    CHECK(c.name && c.name[0] == '/');
    CHECK(c.usage && c.usage[0] == '/');
    CHECK(c.desc && *c.desc);
    CHECK(has(help, c.category));
    CHECK(has(help, c.name));
    CHECK(has(help, c.usage));
    CHECK(has(help, c.desc));
    CHECK(command_known(c.name));
    cats.insert(c.category);
    if (c.aliases && *c.aliases) {
      std::istringstream in(c.aliases);
      std::string a;
      while (in >> a) {
        if (a[0] != '/') a = "/" + a;
        CHECK(has(help, a));
        CHECK(command_known(a));
      }
    }
  }
  CHECK(cats.size() >= 6);
  CHECK(has(help, "/custom scrape"));
  CHECK(has(help, "/dataset [list]"));
  CHECK(command_known("/datasets"));
  CHECK(has(help, "/help"));

  const std::string main = read_file(std::string(DAN_SRC) + "/src/main.cpp");
  CHECK(!main.empty());
  const std::string run = slice(main, "bool run_command(", "static size_t key_offset");
  CHECK(!run.empty());
  std::regex cmd_re("cmd == \"(/[a-z]+)\"");
  std::set<std::string> handled;
  for (std::sregex_iterator it(run.begin(), run.end(), cmd_re), end; it != end; ++it) handled.insert((*it)[1]);
  CHECK(handled.size() > 40);
  for (const std::string &name : handled) {
    if (!command_known(name)) {
      std::fprintf(stderr, "handled command %s is missing from the registry\n", name.c_str());
      CHECK(false);
    }
    CHECK(has(help, name));
  }

  const std::string persona = read_file(std::string(DAN_SRC) + "/src/persona.cpp");
  CHECK(has(persona, "/i "));
  CHECK(has(persona, "/b "));
  CHECK(command_known("/i"));
  CHECK(command_known("/b"));
  CHECK(has(help, "/i <word>"));
  CHECK(has(help, "/b <word>"));

  const std::string mobile = read_file(std::string(DAN_SRC) + "/mobile/ui/index.html");
  CHECK(!mobile.empty());
  const std::string sw = slice(mobile, "switch(c){", "default:");
  CHECK(!sw.empty());
  std::regex case_re("case '([a-z?]+)'");
  std::set<std::string> mobile_cmds;
  for (std::sregex_iterator it(sw.begin(), sw.end(), case_re), end; it != end; ++it) mobile_cmds.insert((*it)[1]);
  CHECK(mobile_cmds.size() > 15);
  const std::string mobile_help = slice(mobile, "const COMMANDS=", "function idle");
  CHECK(!mobile_help.empty());
  CHECK(has(mobile, "grouped by category") || has(mobile_help, "grouped by category"));
  for (const std::string &name : mobile_cmds) {
    std::string shown = name == "?" ? "/?" : "/" + name;
    if (!has(mobile_help, shown)) {
      std::fprintf(stderr, "mobile command %s is missing from mobile /help\n", shown.c_str());
      CHECK(false);
    }
  }

  if (failures) {
    std::fprintf(stderr, "%d check(s) failed\n", failures);
    return 1;
  }
  std::printf("test_help: %d registry rows, %zu desktop handlers, %zu mobile handlers\n", command_help_count(),
              handled.size(), mobile_cmds.size());
  return 0;
}
