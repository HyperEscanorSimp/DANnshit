#include "store.h"
#include "permissions.h"
#include "remote.h"
#include "tools.h"

#include <cstdio>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <sstream>
#include <sys/stat.h>
#include <unistd.h>

namespace fs = std::filesystem;
using std::string;

static int failures = 0;
#define CHECK(c)                                                   \
  do {                                                             \
    if (!(c)) {                                                    \
      std::fprintf(stderr, "%s:%d: CHECK(%s) failed\n", __FILE__, __LINE__, #c); \
      failures++;                                                  \
    }                                                              \
  } while (0)

static bool has(const string &s, const string &sub) { return s.find(sub) != string::npos; }
static Action plan(const string &n, std::map<string, string> args) { return plan_action({n, args}); }
static string run(const string &n, std::map<string, string> args) {
  Action a = plan(n, args);
  if (!a.error.empty()) std::fprintf(stderr, "%s: %s\n", n.c_str(), a.error.c_str());
  CHECK(a.error.empty());
  return run_action(a);
}
static void put(const string &p, const string &s) { std::ofstream(p, std::ios::binary) << s; }
static string get(const string &p) {
  std::ifstream f(p, std::ios::binary);
  std::stringstream ss;
  ss << f.rdbuf();
  return ss.str();
}
static void script(const string &p, const string &body) {
  put(p, "#!/bin/sh\n" + body + "\n");
  fs::permissions(p, fs::perms::owner_all);
}

static void test_prompts() {
  string j = with_tools("SYS");
  CHECK(j.rfind("SYS\n\n# Tools\n\n", 0) == 0);
  CHECK(has(j, "<tools>\n{\"type\": \"function\", \"function\": {\"name\": \"open_app\""));
  CHECK(has(j, "<tool_call>\n{\"name\": <function-name>, \"arguments\": <args-json-object>}\n</tool_call>"));
  string all = tools_json();
  CHECK(!has(all, "edit_task") && has(tools_json(kTaskToolOn), "edit_task"));
  for (const char *n : {"open_app", "open_file", "list_files", "read_file", "write_file", "create_folder",
                        "copy_file", "move_file", "delete_file", "run_command", "set_volume", "set_brightness"})
    for (auto *s : {&j, &all}) CHECK(has(*s, string("\"") + n + "\""));
}

static void test_parse() {
  ToolCall c;
  CHECK(parse_tool_call("Sure.\n<tool_call>\n{\"name\": \"write_file\", \"arguments\": {\"path\": \"a.txt\", "
                        "\"content\": \"hi\\n\\\"there\\\" \\u00e9 \\ud83d\\ude00 \\\\\"}}\n</tool_call>", c));
  CHECK(c.name == "write_file" && c.args["path"] == "a.txt");
  CHECK(c.args["content"] == "hi\n\"there\" \xc3\xa9 \xf0\x9f\x98\x80 \\");
  CHECK(c.order == std::vector<string>({"path", "content"}));

  CHECK(parse_tool_call("<tool_call>{\"arguments\": {\"level\": 42}, \"name\": \"set_volume\"}</tool_call>", c));
  CHECK(c.name == "set_volume" && c.args["level"] == "42");

  CHECK(parse_tool_call("<tool_call>\n<function=write_file>\n<parameter=path>\nnotes/x.md\n</parameter>\n"
                        "<parameter=content>\nline1\n  line2\n\n</parameter>\n</function>\n</tool_call>", c));
  CHECK(c.name == "write_file" && c.args["path"] == "notes/x.md" && c.args["content"] == "line1\n  line2\n");
  CHECK(c.order == std::vector<string>({"path", "content"}));
  CHECK(parse_tool_call("<function=read_file><parameter=path>\nv\n</parameter></function>", c));
  CHECK(c.name == "read_file" && c.args["path"] == "v");

  CHECK(parse_tool_call("<|tool_call_start|>[copy_file(source=\"a, b\", destination='c\\'d'), read_file(path=\"z\")]"
                        "<|tool_call_end|>", c));
  CHECK(c.name == "copy_file" && c.args["source"] == "a, b" && c.args["destination"] == "c'd");
  CHECK(parse_tool_call("<|tool_call_start|>[set_brightness(level=70)]<|tool_call_end|>", c));
  CHECK(c.name == "set_brightness" && c.args["level"] == "70");

  CHECK(parse_tool_call("<think><tool_call>{\"name\": \"delete_file\", \"arguments\": {\"path\": \"x\"}}</tool_call></think>"
                        "<tool_call>{\"name\": \"list_files\", \"arguments\": {\"path\": \".\"}}</tool_call>", c));
  CHECK(c.name == "list_files");
  CHECK(!parse_tool_call("<think><tool_call>{\"name\": \"list_files\", \"arguments\": {}}</tool_call></think>ok", c));
  CHECK(!parse_tool_call("<think><tool_call>{\"name\": \"list_files\", \"arguments\": {}}</tool_call>", c));
  CHECK(!parse_tool_call("just text", c));
  CHECK(!parse_tool_call("<tool_call>{\"name\": \"list_files\", \"arguments\": {\"path\": </tool_call>", c));
  CHECK(!parse_tool_call("<tool_call><function=read_file><parameter=path>\nx", c));
}

static void test_visible() {
  CHECK(visible_text("  \nHello", false) == "Hello");
  CHECK(visible_text("<think>\nhmm\n</think>\n\nHi there", false) == "Hi there");
  CHECK(visible_text("<think>still thinking", true) == "");
  CHECK(visible_text("<think>cut off", false) == "");
  CHECK(visible_text("Okay.<tool_call>{\"name\": \"x\"}</tool_call>after", false) == "Okay.");
  CHECK(visible_text("Okay.<|tool_call_start|>[x()]<|tool_call_end|>", false) == "Okay.");
  CHECK(visible_text("Okay.<function=x></function>", false) == "Okay.");
  CHECK(visible_text("Okay.<tool_c", true) == "Okay.");
  CHECK(visible_text("<thi", true) == "");
  CHECK(visible_text("Okay.<|tool", true) == "Okay.");
  CHECK(visible_text("Okay.<tool_c", false) == "Okay.<tool_c");
  CHECK(visible_text("a < b", true) == "a < b");
  CHECK(visible_text("<think><tool_call>x</tool_call></think>Done", true) == "Done");
}

static void test_plan(const string &home) {
  Action a = plan("write_file", {{"path", "docs/../new.txt"}, {"content", "hello"}});
  CHECK(a.error.empty() && a.a == home + "/new.txt" && a.b == "hello" && a.argv.empty());
  CHECK(has(a.summary, home + "/new.txt") && has(a.summary, "hello") && !has(a.summary, "Overwrite"));
  CHECK(!fs::exists(home + "/new.txt"));

  a = plan("list_files", {{"path", "~/"}});
  CHECK(a.error.empty() && a.a == home);
  a = plan("list_files", {{"path", "/tmp/./"}});
  CHECK(a.error.empty() && a.a == "/tmp");

  a = plan("run_command", {{"command", "touch planned"}});
  CHECK(a.error.empty() && has(a.summary, "touch planned"));
  CHECK(a.argv == std::vector<string>({"/bin/sh", "-c", "touch planned"}));
  CHECK(!fs::exists(home + "/planned"));

  CHECK(!plan("nope", {}).error.empty());
  CHECK(!plan("read_file", {}).error.empty());
  CHECK(!plan("write_file", {{"path", "x"}}).error.empty());
  CHECK(!plan("write_file", {{"path", "x"}, {"content", string(70000, 'a')}}).error.empty());
  CHECK(!plan("run_command", {{"command", string(800, 'a')}}).error.empty());
  CHECK(!plan("delete_file", {{"path", "~"}}).error.empty());
  CHECK(!plan("delete_file", {{"path", "."}}).error.empty());
  CHECK(!plan("delete_file", {{"path", "/"}}).error.empty());
  CHECK(!plan("set_volume", {{"level", "101"}}).error.empty());
  CHECK(!plan("set_brightness", {{"level", "up"}}).error.empty());

  for (const char *c : {"sudo ls", "ls; su root", "/usr/bin/doas id", "pkexec id", "run0 id", "gksu x", "kdesu x",
                        "s'u'do id", "echo $(sudo id)"})
    CHECK(!plan("run_command", {{"command", c}}).error.empty());
  CHECK(!plan("open_app", {{"app", "sudo"}}).error.empty());
  CHECK(plan("run_command", {{"command", "echo summary"}}).error.empty());

  Action bad = plan("nope", {});
  CHECK(has(run_action(bad), "Error"));
}

static void test_files(const string &home) {
  CHECK(has(run("create_folder", {{"path", "work"}}), "Created"));
  CHECK(fs::is_directory(home + "/work"));
  CHECK(has(run("write_file", {{"path", "work/a.txt"}, {"content", "one"}}), "Wrote"));
  CHECK(get(home + "/work/a.txt") == "one");
  Action a = plan("write_file", {{"path", "~/work/a.txt"}, {"content", "two"}});
  CHECK(has(a.summary, "Overwrite"));
  run_action(a);
  CHECK(run("read_file", {{"path", "work/a.txt"}}) == "two");

  CHECK(has(run("copy_file", {{"source", "work/a.txt"}, {"destination", "work/b.txt"}}), "Copied"));
  CHECK(get(home + "/work/b.txt") == "two" && fs::exists(home + "/work/a.txt"));
  CHECK(!plan("copy_file", {{"source", "work/a.txt"}, {"destination", "work/b.txt"}}).error.empty());
  CHECK(!plan("move_file", {{"source", "work/a.txt"}, {"destination", "work/b.txt"}}).error.empty());

  a = plan("move_file", {{"source", "work/b.txt"}, {"destination", "work/c.txt"}});
  put(home + "/work/c.txt", "keep");
  CHECK(has(run_action(a), "Error") && get(home + "/work/c.txt") == "keep");
  fs::remove(home + "/work/c.txt");
  CHECK(has(run_action(a), "Moved"));
  CHECK(!fs::exists(home + "/work/b.txt") && fs::exists(home + "/work/c.txt"));

  CHECK(run("list_files", {{"path", "work"}}) == "a.txt\nc.txt");
  CHECK(!plan("delete_file", {{"path", "work"}}).error.empty());
  run("delete_file", {{"path", "work/a.txt"}});
  run("delete_file", {{"path", "work/c.txt"}});
  run("delete_file", {{"path", "work"}});
  CHECK(!fs::exists(home + "/work"));

  put(home + "/bin.dat", string("ab\0cd", 5));
  CHECK(has(run("read_file", {{"path", "bin.dat"}}), "binary"));
  put(home + "/big.txt", "START" + string(5000, 'z') + "END");
  string big = run("read_file", {{"path", "big.txt"}});
  CHECK(big.size() <= 4000 && has(big, "skipped") && has(big, "START") && has(big, "END"));
}

static void test_exec(const string &home) {
  CHECK(run("run_command", {{"command", "pwd"}}) == home);
  CHECK(has(run("run_command", {{"command", "echo oops >&2; exit 3"}}), "oops\n[exit code 3]"));
  CHECK(has(run("run_command", {{"command", "grep NoNewPrivs /proc/self/status"}}), "1"));
  CHECK(run("run_command", {{"command", "cat; echo eof"}}) == "eof");
  CHECK(run("run_command", {{"command", "sleep 30 & echo bg"}}) == "bg");
  CHECK(run("run_command", {{"command", "yes | head -c 100000"}}).size() <= 2000);

  string bin = home + "/bin";
  fs::create_directory(bin);
  string old = getenv("PATH") ? getenv("PATH") : "";
  setenv("PATH", bin.c_str(), 1);
  CHECK(!plan("set_volume", {{"level", "50"}}).error.empty());
  CHECK(!plan("set_brightness", {{"level", "50"}}).error.empty());

  script(bin + "/amixer", "echo \"$@\"");
  CHECK(has(plan("set_volume", {{"level", "mute"}}).summary, bin + "/amixer sset Master mute"));
  script(bin + "/pactl", "echo \"$@\"");
  CHECK(has(plan("set_volume", {{"level", "up"}}).summary, bin + "/pactl set-sink-volume @DEFAULT_SINK@ +5%"));
  script(bin + "/wpctl", "echo \"$@\"");
  CHECK(run("set_volume", {{"level", "40"}}) == "set-volume @DEFAULT_AUDIO_SINK@ 40%");
  script(bin + "/brightnessctl", "echo \"$@\"");
  CHECK(run("set_brightness", {{"level", "60"}}) == "set 60%");

  script(bin + "/xdg-open", "echo \"$1\" > opened");
  Action a = plan("open_file", {{"path", "big.txt"}});
  CHECK(a.detach && has(a.summary, bin + "/xdg-open " + home + "/big.txt"));
  CHECK(has(run_action(a), "Launched"));
  for (int i = 0; i < 200 && get(home + "/opened").empty(); i++) usleep(10000);
  CHECK(get(home + "/opened") == home + "/big.txt\n");

  script(bin + "/zzfakeapp", "echo \"$@\" > launched");
  a = plan("open_app", {{"app", "zzfakeapp"}});
  CHECK(a.error.empty() && a.detach && a.argv == std::vector<string>({bin + "/zzfakeapp"}));

  string apps = home + "/.local/share/applications";
  fs::create_directories(apps);
  put(apps + "/zz.fake.desktop",
      "[Desktop Entry]\nType=Application\nName=Zz Fake Editor\nExec=zzfakeapp --title \"My App\" %U\n"
      "[Desktop Action new]\nName=Other\nExec=zzfakeapp --wrong\n");
  put(apps + "/zz2.desktop", "[Desktop Entry]\nName=Zz Fake Editor Plus\nExec=zzfakeapp --plus\n");
  put(apps + "/zz3.desktop", "[Desktop Entry]\nName=Zz Root Thing\nExec=pkexec zzfakeapp\n");
  script(bin + "/pkexec", "true");
  a = plan("open_app", {{"app", "zz fake editor"}});
  CHECK(a.argv == std::vector<string>({bin + "/zzfakeapp", "--title", "My App"}));
  CHECK(plan("open_app", {{"app", "ZZ.FAKE"}}).argv == a.argv);
  CHECK(plan("open_app", {{"app", "zz fake"}}).argv == a.argv);
  CHECK(plan("open_app", {{"app", "editor plus"}}).argv.back() == "--plus");
  CHECK(!plan("open_app", {{"app", "zz root thing"}}).error.empty());
  CHECK(has(run_action(a), "Launched"));
  for (int i = 0; i < 200 && get(home + "/launched").empty(); i++) usleep(10000);
  CHECK(get(home + "/launched") == "--title My App\n");
  setenv("PATH", old.c_str(), 1);
}

static void test_permissions(const string &home) {
  string cfg = home + "/.config/matrixchat", data = home + "/.local/share/matrixchat";
  fs::create_directories(cfg);
  fs::create_directories(data + "/models");
  fs::create_directories(home + "/work/sub");
  fs::create_directories(home + "/other");
  fs::create_directories(home + "/workshop");
  put(home + "/work/a.txt", "a");
  put(home + "/other/b.txt", "b");
  put(home + "/workshop/c.txt", "c");
  fs::create_directory_symlink(home + "/other", home + "/work/escape");
  fs::create_symlink(home + "/other/b.txt", home + "/work/link.txt");
  fs::create_symlink(home + "/other/none.txt", home + "/work/dangling");
  fs::create_directory_symlink(home + "/work/sub", home + "/work/inner");

  Permissions p;
  p.load(cfg, data);
  auto ok = [&](const string &n, std::map<string, string> args) {
    Action a = plan(n, args);
    if (!a.error.empty()) std::fprintf(stderr, "%s: %s\n", n.c_str(), a.error.c_str());
    CHECK(a.error.empty());
    return p.approve(a);
  };
  CHECK(!p.create_dirs && p.dirs.empty());
  CHECK(!ok("read_file", {{"path", "work/a.txt"}}));
  CHECK(!ok("create_folder", {{"path", "newdir"}}));

  p.create_dirs = true;
  Action et;
  et.tool = kEditTask, et.a = home + "/work/a.txt";
  CHECK(!p.approve(et));
  CHECK(ok("create_folder", {{"path", "newdir/deep"}}));
  CHECK(!ok("create_folder", {{"path", cfg + "/x"}}));
  CHECK(!ok("create_folder", {{"path", data + "/x"}}));
  CHECK(!ok("read_file", {{"path", "work/a.txt"}}));
  p.create_dirs = false;

  for (const string &bad : {string("~"), string("/"), string(".config"), cfg, data, data + "/models",
                            string("work/../.local/share"), string("missing"), string("work/a.txt")})
    CHECK(!p.grant(bad).empty());
  fs::create_directory_symlink(cfg, home + "/cfglink");
  CHECK(!p.grant("cfglink").empty());
  CHECK(p.dirs.empty());

  CHECK(p.grant("work").empty());
  CHECK(p.dirs.size() == 1 && p.dirs[0] == home + "/work");
  CHECK(!p.grant(home + "/work/sub/..").empty());

  CHECK(ok("list_files", {{"path", "work"}}));
  CHECK(ok("list_files", {{"path", "work/sub"}}));
  CHECK(ok("read_file", {{"path", "work/a.txt"}}));
  CHECK(ok("write_file", {{"path", "work/sub/n.txt"}, {"content", "n"}}));
  CHECK(ok("write_file", {{"path", "work/a.txt"}, {"content", "n"}}));
  CHECK(ok("create_folder", {{"path", "work/sub/x/y"}}));
  CHECK(ok("copy_file", {{"source", "work/a.txt"}, {"destination", "work/sub"}}));
  CHECK(ok("move_file", {{"source", "work/a.txt"}, {"destination", "work/z.txt"}}));
  CHECK(ok("delete_file", {{"path", "work/a.txt"}}));

  CHECK(!ok("read_file", {{"path", "work/../other/b.txt"}}));
  CHECK(!ok("read_file", {{"path", "work/escape/b.txt"}}));
  CHECK(!ok("read_file", {{"path", "work/link.txt"}}));
  CHECK(!ok("write_file", {{"path", "work/link.txt"}, {"content", "x"}}));
  CHECK(!ok("write_file", {{"path", "work/escape/n.txt"}, {"content", "x"}}));
  CHECK(!ok("list_files", {{"path", "work/escape"}}));
  CHECK(!ok("delete_file", {{"path", "work/link.txt"}}));
  CHECK(!ok("create_folder", {{"path", "work/escape/new"}}));
  CHECK(!ok("create_folder", {{"path", "work/../outside"}}));
  CHECK(!ok("read_file", {{"path", "workshop/c.txt"}}));
  CHECK(!ok("copy_file", {{"source", "work/a.txt"}, {"destination", "other/a.txt"}}));
  CHECK(!ok("copy_file", {{"source", "other/b.txt"}, {"destination", "work/b.txt"}}));
  CHECK(!ok("move_file", {{"source", "work/a.txt"}, {"destination", "work/escape"}}));
  CHECK(!ok("move_file", {{"source", "other/b.txt"}, {"destination", "work/b.txt"}}));
  CHECK(!ok("run_command", {{"command", "ls work"}}));
  Action open;
  open.tool = "open_file";
  open.a = home + "/work/a.txt";
  CHECK(!p.approve(open));
  CHECK(canonical_path(home + "/work/dangling").empty());
  CHECK(canonical_path(home + "/work/escape/../x") == home + "/x");

  Action inner = plan("write_file", {{"path", "work/inner/i.txt"}, {"content", "i"}});
  CHECK(p.approve(inner) && inner.a == home + "/work/sub/i.txt");
  string res = run_action(inner);
  CHECK(get(home + "/work/sub/i.txt") == "i");
  p.log("chat", inner, res);
  CHECK(has(p.recent(1), "[chat] Create the new file " + home + "/work/sub/i.txt"));

  fs::create_hard_link(home + "/other/b.txt", home + "/work/hard.txt");
  CHECK(!ok("write_file", {{"path", "work/hard.txt"}, {"content", "x"}}));

  CHECK(p.grant("other").empty());
  CHECK(ok("copy_file", {{"source", "work/a.txt"}, {"destination", "other/a.txt"}}));
  CHECK(p.revoke("other"));
  CHECK(!ok("copy_file", {{"source", "work/a.txt"}, {"destination", "other/a.txt"}}));

  Permissions again;
  again.load(cfg, data);
  CHECK(again.dirs == p.dirs && !again.create_dirs);
  put(cfg + "/permissions", "create_dirs=1\ndir=" + home + "\ndir=" + data + "\n");
  again.load(cfg, data);
  CHECK(again.create_dirs && again.dirs.empty());

  CHECK(p.grant("workshop").empty());
  fs::rename(home + "/workshop", home + "/moved");
  fs::create_directory_symlink(home + "/other", home + "/workshop");
  CHECK(!ok("read_file", {{"path", "workshop/b.txt"}}));
  CHECK(p.revoke("all") && p.dirs.empty());
  CHECK(!ok("read_file", {{"path", "work/a.txt"}}));
}

static void test_writes(const string &home) {
  string game = home + "/game", venv = game + "/.venv";
  fs::create_directories(venv + "/bin");
  fs::create_directories(venv + "/lib/python3/site-packages");
  fs::create_symlink("/usr/bin/python3", venv + "/bin/python");
  fs::create_symlink("python", venv + "/bin/python3");
  fs::create_symlink("lib", venv + "/lib64");
  fs::create_symlink("/nonexistent/python", venv + "/bin/broken");
  put(venv + "/pyvenv.cfg", "home = /usr/bin\n");
  put(venv + "/lib/python3/site-packages/mod.py", "x = 1\n");

  Permissions p;
  p.load(home + "/.config/matrixchat", home + "/.local/share/matrixchat");
  p.dirs.clear();
  p.create_dirs = false;
  CHECK(p.grant("game").empty());
  auto ok = [&](const string &n, std::map<string, string> args) {
    Action a = plan(n, args);
    return a.error.empty() && p.approve(a);
  };
  string body(8000, 'g');
  Action w = plan("write_file", {{"path", "game/progress.txt"}, {"content", body}});
  CHECK(w.error.empty() && p.approve(w));
  CHECK(has(run_action(w), "Wrote 8000 bytes"));
  CHECK(get(game + "/progress.txt") == body);
  CHECK(ok("write_file", {{"path", "game/progress.txt"}, {"content", "next"}}));
  CHECK(ok("list_files", {{"path", "game"}}));
  CHECK(ok("list_files", {{"path", "game/.venv/bin"}}));
  CHECK(ok("read_file", {{"path", "game/.venv/lib64/python3/site-packages/mod.py"}}));
  CHECK(ok("write_file", {{"path", "game/.venv/lib64/note.txt"}, {"content", "n"}}));
  CHECK(!ok("read_file", {{"path", "game/.venv/bin/python3"}}));
  CHECK(!ok("write_file", {{"path", "game/.venv/bin/python"}, {"content", "x"}}));
  CHECK(!ok("delete_file", {{"path", "game/.venv/bin/python"}}));
  CHECK(canonical_path(venv + "/bin/broken").empty());
  CHECK(!plan("write_file", {{"path", "game/big.txt"}, {"content", string(70000, 'x')}}).error.empty());
  CHECK(cut_off_tool_call("<tool_call>\n<function=write_file>\n<parameter=content>\nhalf"));
  CHECK(!cut_off_tool_call("plain text"));
  CHECK(!cut_off_tool_call("<tool_call>\n<function=list_files>\n<parameter=path>\n.\n</parameter>\n</function>\n</tool_call>"));
  Action nested = plan("write_file", {{"path", "game/ideas/levels/one.txt"}, {"content", "level"}});
  CHECK(nested.error.empty() && has(nested.summary, "missing folders"));
  CHECK(!fs::exists(game + "/ideas"));
  CHECK(p.approve(nested) && has(nested.summary, "missing folders"));
  CHECK(has(run_action(nested), "Wrote"));
  CHECK(get(game + "/ideas/levels/one.txt") == "level");
  CHECK(!ok("write_file", {{"path", "elsewhere/new/x.txt"}, {"content", "x"}}));
  CHECK(!plan("write_file", {{"path", "game/progress.txt/sub/x.txt"}, {"content", "x"}}).error.empty());
  put(game + "/log.txt", "one");
  CHECK(has(run("append_file", {{"path", "game/log.txt"}, {"content", "two\n"}}), "Appended"));
  CHECK(get(game + "/log.txt") == "one\ntwo\n");
  CHECK(has(run("append_file", {{"path", "game/fresh/new.txt"}, {"content", "hi"}}), "Appended"));
  CHECK(get(game + "/fresh/new.txt") == "hi");
  Action ed = plan("edit_file", {{"path", "game/log.txt"}, {"old_text", "two"}, {"new_text", "2"}});
  CHECK(ed.error.empty() && p.approve(ed) && has(ed.summary, "Edit " + game + "/log.txt"));
  CHECK(p.backup(ed).empty());
  CHECK(has(run_action(ed), "Edited"));
  CHECK(get(game + "/log.txt") == "one\n2\n");
  CHECK(run_action(ed).rfind("Error: ", 0) == 0);
  CHECK(!plan("edit_file", {{"path", "game/log.txt"}, {"old_text", "zzz"}, {"new_text", "x"}}).error.empty());
  Action ap = plan("edit_file", {{"path", "game/log.txt"}, {"old_text", ""}, {"new_text", "three"}});
  CHECK(ap.error.empty() && ap.tool == "append_file" && ap.b == "three");
  CHECK(!plan("edit_file", {{"path", "game/log.txt"}, {"old_text", ""}, {"new_text", ""}}).error.empty());
  put(game + "/dup.txt", "a a");
  CHECK(!plan("edit_file", {{"path", "game/dup.txt"}, {"old_text", "a"}, {"new_text", "b"}}).error.empty());
  CHECK(ok("append_file", {{"path", "game/log.txt"}, {"content", "x"}}));
  CHECK(!ok("append_file", {{"path", "outside.txt"}, {"content", "x"}}));
  CHECK(!ok("append_file", {{"path", "game/../outside.txt"}, {"content", "x"}}));
  put(home + "/outside.txt", "secret");
  fs::create_symlink(home + "/outside.txt", game + "/out-link.txt");
  CHECK(!ok("append_file", {{"path", "game/out-link.txt"}, {"content", "x"}}));
  CHECK(!ok("edit_file", {{"path", "game/out-link.txt"}, {"old_text", "secret"}, {"new_text", "x"}}));
  CHECK(!ok("edit_file", {{"path", "outside.txt"}, {"old_text", "secret"}, {"new_text", "x"}}));

  auto saved = p.backups();
  CHECK(saved.size() == 1 && saved[0].path == game + "/log.txt");
  CHECK(p.restore(saved[0]).empty());
  CHECK(get(game + "/log.txt") == "one\ntwo\n");
  saved = p.backups();
  CHECK(saved.size() == 2 && get(saved[0].dir + "/content") == "one\n2\n");
  Action fresh = plan("write_file", {{"path", "game/brand-new.txt"}, {"content", "x"}});
  CHECK(p.backup(fresh).empty() && p.backups().size() == 2);
  p.revoke("all");
}

int main() {
  char tmpl[] = "/tmp/test_tools_home_XXXXXX";
  if (!mkdtemp(tmpl)) return 1;
  string home = fs::canonical(tmpl).string();
  setenv("HOME", home.c_str(), 1);
  test_prompts();
  test_parse();
  test_visible();
  test_plan(home);
  test_files(home);
  test_exec(home);
  test_permissions(home);
  test_writes(home);
  {
    // PBKDF2-HMAC-SHA256 test vector.
    CHECK(check_key("password", "pbkdf2$4096$30313233343536373839616263646566$615eeee652a9fe1cf9f427d6218526a937add018079854b2aa11875d759837ac"));
    std::string h = hash_key("correct horse battery", 1000);
    CHECK(h.find("correct") == string::npos);
    CHECK(check_key("correct horse battery", h));
    CHECK(!check_key("wrong", h));
    CHECK(hash_key("x", 10) != hash_key("x", 10));
    CHECK(random_hex(24).size() == 48 && random_hex(24) != random_hex(24));

    Remote r;
    r.load(home);
    CHECK(r.mode == "off" && !r.on() && !r.has_key());
    CHECK(!r.start("local", 18765).empty());
    r.hash = h;
    CHECK(!r.start("0.0.0.0", 18765).empty());
    CHECK(!r.start("local", 80).empty());
    r.save();
    struct stat st;
    CHECK(stat((home + "/remote").c_str(), &st) == 0 && (st.st_mode & 0777) == 0600);
    Remote r2;
    r2.load(home);
    CHECK(r2.hash == h && r2.mode == "off");

    string e;
    int code = 0;
    string s1 = r.login("correct horse battery", 1000, e, code, "100.64.1.2");
    auto log = r.sign_ins(10);
    CHECK(log.size() == 1 && log[0].find("100.64.1.2  success") != string::npos);
    CHECK(!s1.empty() && code == 200 && r.authorized("Bearer " + s1));
    CHECK(!r.authorized("Bearer nope") && !r.authorized(""));
    for (int i = 0; i < 5; i++) CHECK(r.login("bad", 1000, e, code).empty() && code == 401);
    CHECK(r.login("correct horse battery", 1010, e, code).empty() && code == 429);
    log = r.sign_ins(10);
    CHECK(log.size() == 6 && log.back().find("failure") != string::npos);
    for (auto &l : log) CHECK(l.find("bad") == string::npos && l.find("horse") == string::npos);
    CHECK(r.login("bad", 1031, e, code).empty() && code == 401);
    CHECK(r.login("correct horse battery", 1070, e, code).empty() && code == 429);
    CHECK(!r.login("correct horse battery", 1092, e, code).empty());
    r.logout("Bearer " + s1);
    CHECK(!r.authorized("Bearer " + s1));
    string s2 = r.login("correct horse battery", 1100, e, code);
    r.set_key("another long access key");
    CHECK(!r.authorized("Bearer " + s2));
    CHECK(r.login("correct horse battery", 1101, e, code).empty());
    CHECK(r.contains_key("I use another long access key daily."));
    CHECK(!r.contains_key("I like tea."));
    Remote r3;
    r3.hash = hash_key("matrix-remote-test-key", 100);
    CHECK(r3.contains_key("I use matrix-remote-test-key."));
    CHECK(!r.login("another long access key", 1102, e, code).empty());
  }
  {
    setenv("XDG_CONFIG_HOME", (home + "/pc").c_str(), 1);
    setenv("XDG_DATA_HOME", (home + "/pd").c_str(), 1);
    fs::create_directories(home + "/pc/matrixchat");
    std::ofstream(home + "/pc/matrixchat/personality.txt") << "You are Matrix, a witty," << (kDefaultPersonality + 21) << "\n";
    Store st;
    st.init();
    CHECK(st.personality == kDefaultPersonality);
    CHECK(st.profile == kDefaultProfile && st.profile.size() < 500);
    st.set_profile("Your name is Test.");
    st.set_personality("You are Matrix, my custom helper.");
    Store st2;
    st2.init();
    CHECK(st2.personality == "You are Matrix, my custom helper.");
    CHECK(st2.profile == "Your name is Test.");
    st2.set_profile(string(2000, 'x'));
    CHECK(st2.profile.size() == kMaxProfile);
    st2.set_user_profile("I am Sam and I build games.");
    Store st3;
    st3.init();
    CHECK(st3.user_profile == "I am Sam and I build games.");
    st3.set_user_profile("");
    CHECK(!fs::exists(home + "/pc/matrixchat/user-profile.txt"));
    CHECK(!looks_secret(kDefaultProfile));
    CHECK(!looks_secret("I am Sam, I live in Austin and like chess."));
    CHECK(looks_secret("my password is hunter2"));
    CHECK(looks_secret("api key: abc"));
    CHECK(looks_secret("use sk-abcdefghijklmnop1234"));
    CHECK(looks_secret("key 82f69661785515328acd4b13899b85ca"));
    st3.append_history({Role::User, "first chat", 0, ""});
    int two = st3.new_chat();
    CHECK(two != 1 && st3.current_title().empty() && st3.load_history().empty());
    st3.append_history({Role::User, "hello\nthere", 0, ""});
    st3.append_history({Role::User, "second", 0, ""});
    CHECK(st3.current_title() == "hello there");
    st3.set_plain(true);
    Store st4;
    st4.init();
    CHECK(st4.plain_chat() && !st4.chats[0].plain);
    CHECK(st4.chat == two && st4.chats.size() == 2 && st4.chats[0].title == "first chat");
    st4.clear_history();
    CHECK(st4.current_title().empty() && st4.load_chat(1).size() == 1);
    st4.append_history({Role::User, "again", 0, ""});
    CHECK(st4.current_title() == "again");
    CHECK(st4.delete_chat(two) && st4.chat == 1 && st4.chats.size() == 1);
    unsetenv("XDG_CONFIG_HOME");
    unsetenv("XDG_DATA_HOME");
  }
  {
    std::vector<Message> v = {{Role::User, "", 0, "Plan a trip to Paris"}, {Role::Notice, "", 0, "paris"}, {Role::Assistant, "", 0, "Rome"}};
    auto h = find_in_chat(3, v, "paris");
    CHECK(h.size() == 1 && h[0].chat == 3 && h[0].msg == 0 && h[0].at == 15 && h[0].len == 5);
    CHECK(find_in_chat(3, v, "paris trip").size() == 1 && find_in_chat(3, v, "paris rome").empty());
  }
  fs::remove_all(home);
  if (failures) {
    std::fprintf(stderr, "%d failure(s)\n", failures);
    return 1;
  }
  std::puts("all tests passed");
  return 0;
}
