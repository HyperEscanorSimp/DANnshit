#include "tools.h"
#include "workflows.h"
#include "skills.h"
#include "filesearch.h"
#include "style.h"
#include "peers.h"
#include "remote.h"
#include "specs.h"
#include "vision.h"
#include "chat.h"
#include "models.h"
#include "tasks.h"
#include "todo.h"
#include "update.h"
#include "prebuilt.h"
#include "guess.h"
#include <thread>
#include "web.h"
#include "upload.h"
#include "voice.h"
#include "imagegen.h"
#include "mediagen.h"
#include "custom.h"
#include "datasets.h"
#include "scrape.h"
#include "persona.h"
#include "brave.h"
#include "editor.h"
#include "upgrade.h"
#include "threads.h"

#include <atomic>
#include <cstdio>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <future>
#include <sstream>
#include <string>
#include <unistd.h>

static int failures = 0;
#define CHECK(x)                                                    \
  do {                                                              \
    if (!(x)) {                                                     \
      std::fprintf(stderr, "%s:%d: %s\n", __FILE__, __LINE__, #x); \
      failures++;                                                   \
    }                                                               \
  } while (0)

static std::string join(const std::vector<PromptPart> &parts) {
  std::string s;
  for (auto &p : parts) s += p.text;
  return s;
}


static void test_markers() {
  auto run = [](const std::vector<std::string> &pieces, std::vector<std::string> stops = {}) {
    StopFilter f(std::move(stops));
    std::string out;
    for (auto &p : pieces) {
      CHECK(!f.stopped());
      out += f.feed(p);
      CHECK(out.find("<|im_") == std::string::npos);
      if (f.stopped()) return out + "[stop]";
    }
    return out + f.rest();
  };
  CHECK(run({"Hi", "<", "|", "im", "_", "end", "|", ">"}).substr(0, 2) == "Hi");
  CHECK(run({"Hi", "<", "|", "im", "_", "end"}) == "Hi[stop]");
  CHECK(run({"Hi<|im_end|>more"}) == "Hi[stop]");
  CHECK(run({"Hi\n<|im_", "start|>user"}) == "Hi\n[stop]");
  CHECK(run({"<|im_end|>"}) == "[stop]");
  CHECK(run({"Hi", "<", "|", "im", "_"}) == "Hi");
  CHECK(run({"Use ", "<", "b", ">", "bold", "</", "b", ">", " or a <", "|", " b <"}) == "Use <b>bold</b> or a <| b <");
  CHECK(run({"<|im", "age|>"}) == "<|image|>");
  CHECK(run({"Yes. ", "US", "ER", ":", " next"}, {"USER:"}) == "Yes. [stop]");
  CHECK(run({"The US", " ER"}, {"USER:"}) == "The US ER");

  CHECK(cut_turn_marker("Hi<|im_end|>\nmore") == "Hi");
  CHECK(cut_turn_marker("<|im_end|>\nHi<|im_start|>user") == "Hi");
  CHECK(cut_turn_marker("<|im_end") == "");
  CHECK(cut_turn_marker(" a <b> c ") == " a <b> c ");
  CHECK(visible_text("Hi<|im_end|>\n<|im_start|>user", false) == "Hi");

  CHECK(guess_format("spicyboros-7b-2.2.Q4_K_M.gguf") == "airoboros");
  CHECK(guess_format("spicyboros-7b-2.2-IQ4_XS.gguf") == "airoboros");
  CHECK(guess_format("airoboros-l2-13b-3.1.Q4_K_M.gguf") == "llama2");
  CHECK(pick_format({"model.gguf", "Spicyboros 7b 2.2"}, false) == "airoboros");
  CHECK(pick_format({"model.gguf", "LLaMA v2"}, false) == "vicuna");
  CHECK(pick_format({"openhermes-2.5-mistral-7b.Q4_K_M.gguf"}, true) == "chatml");
  Message u{Role::User, "Hi", 0, ""}, bad{Role::Assistant, "Hello<|im_end|>\n<|im_start|>user", 0, ""},
      empty{Role::Assistant, "<|im_end|>", 0, ""}, bye{Role::User, "Bye", 0, ""};
  ChatTemplate air("", "", "<s>", "</s>", "airoboros");
  {
    // A stand-in for LFM3's template, which accepts tools offered partway through a chat.
    std::string src = "{# <additional_tools> defer_loading #}{% for m in messages %}<|im_start|>{{ m.role }}\n{{ m.content }}"
                      "{% if m.tool_calls %}{% for c in m.tool_calls %}<tool_call>{{ c.function.name }}{{ c.function.arguments | tojson }}</tool_call>{% endfor %}{% endif %}"
                      "{% if loop.first and tools %}<tools>{% for t in tools %}{{ t | tojson }}{% endfor %}</tools>{% endif %}<|im_end|>\n{% endfor %}"
                      "{% if add_generation_prompt %}<|im_start|>assistant\n{% endif %}";
    ChatTemplate lfm(src, "", "", "<|im_end|>");
    std::string late = lfm.late_tools(kModelToolOn);
    CHECK(late.find("\"switch_model\"") != std::string::npos && late.find("<tools>") != std::string::npos);
    CHECK(late.find("read_file") == std::string::npos && lfm.late_tools(0).empty());
    CHECK(air.late_tools(kModelToolOn).empty());
    CHECK(ChatTemplate(src.substr(src.find("#}") + 2), "", "", "<|im_end|>").late_tools(kModelToolOn).empty());
  }
  CHECK(join(air.render("A chat.", {&u, &bad, &bye}, false, false)) ==
        "<s>A chat.\nUSER: Hi\nASSISTANT: Hello</s>USER: Bye\nASSISTANT:");
  CHECK(join(air.render("A chat.", {&u, &empty, &bye}, false, false)).find("ASSISTANT: (no reply)</s>") != std::string::npos);
}

static void test_threads() {
  // Seconds for `tokens` tokens when a token takes `all` with every core and `fewer` with one core left free.
  auto run = [](ThreadTuner &t, int tokens, double all, double fewer) {
    double sum = 0;
    for (int i = 0; i < tokens; i++) {
      double s = t.threads() == 4 ? all : fewer;
      sum += s;
      t.token(s);
    }
    return sum;
  };
  ThreadTuner t(4);
  CHECK(run(t, 300, 1, 1.33) < 300 * 1.05);
  CHECK(t.threads() == 4);
  // Another program starts using a core, then stops.
  CHECK(run(t, 300, 4.6, 1.4) < 300 * 1.4 * 1.15);
  CHECK(t.threads() == 3);
  run(t, 600, 1, 1.33);
  CHECK(t.threads() == 4);
  t.start(true);
  CHECK(t.threads() == 3);
  run(t, 600, 1, 1.33);
  CHECK(t.threads() == 4);
  ThreadTuner one(1);
  CHECK(run(one, 20, 1, 1) == 20 && one.threads() == 1);
  CHECK(prompt_threads(4, 4, 0.2) == 4 && prompt_threads(4, 4, 0.8) == 3 && prompt_threads(4, 4, 3.9) == 2);
  CHECK(prompt_threads(8, 16, 4) == 8 && prompt_threads(1, 1, 1) == 1);
  CpuUse a{10, 100, 5}, b{12, 108, 11};
  CHECK(b.others_since(a) == 1 && a.others_since(a) < 0 && b.others_since(CpuUse()) < 0);
}

static void sh(const std::string &c) {
  if (std::system(c.c_str()) != 0) {
    std::fprintf(stderr, "failed: %s\n", c.c_str());
    failures++;
  }
}
static void put(const std::string &p, const std::string &s) { std::ofstream(p) << s; }
static std::string get(const std::string &p) {
  std::ifstream f(p);
  std::stringstream ss;
  ss << f.rdbuf();
  return ss.str();
}
static std::string out_of(const std::string &c) {
  FILE *f = popen(c.c_str(), "r");
  char b[256] = {0};
  if (!fgets(b, sizeof b, f)) b[0] = 0;
  pclose(f);
  return trim(b);
}
static std::string wait_for(Updater &u, bool &installed) {
  for (int i = 0; i < 1200; i++) {
    UpdateState st = u.state();
    std::string m = u.poll(installed);
    if (!m.empty() || installed) return m;
    if (st != UpdateState::Checking && st != UpdateState::Building) return u.poll(installed);
    usleep(50000);
  }
  return "timeout";
}

static void test_build_progress() {
  BuildProgress p;
  p.jobs = 2;
  auto line = [&](const std::string &s, bool dry = false) { p.feed((s + "\n").data(), s.size() + 1, dry); };
  auto cc = [](int n) { return "[ 5%] Building CXX object CMakeFiles/matrixchat.dir/src/f" + std::to_string(n) + ".cpp.o"; };
  for (int i = 0; i < 40; i++) line(cc(i), true);
  CHECK(p.total == 40 && p.started == 0 && p.text(3) == "0:03");
  for (int i = 0; i < 21; i++) line(cc(i));
  CHECK(p.text(10) == "50%, file 21 of 40, 0:10");
  CHECK(p.text(600) == "50%, file 21 of 40, about 13 min left");
  // Output can arrive in pieces.
  p.feed("[ 9%] Building CXX obj", 22, false);
  CHECK(p.started == 21);
  line("ect a/b.cpp.o");
  CHECK(p.started == 22);
  line("[ 40%] Building CXX object sc/third_party/a.cpp.o");
  CHECK(p.total == 40 + 255 && p.started == 23);
  line("[100%] Linking CXX executable matrixchat");
  CHECK(p.text(65) == "finishing, 1:05");
  p.clear();
  line("[3/12] Building CXX object a.cpp.obj");
  CHECK(p.total == 12 && p.started == 1);
}

static void test_update(const std::string &dir) {
  namespace fs = std::filesystem;
  std::string root = dir + "/up", origin = root + "/origin", work = root + "/work", repo = root + "/repo",
              data = root + "/data", exe = root + "/bin/matrixchat";
  fs::create_directories(work);
  fs::create_directories(data);
  fs::create_directories(root + "/bin");
  std::string g = "git -c user.name=t -c user.email=t@t -C " + work + " ";
  auto version = [&](const std::string &v) {
    put(work + "/main.c", "#include <stdio.h>\nint main(void){puts(\"matrixchat " + v + "\");return 0;}\n");
  };
  put(work + "/CMakeLists.txt", "cmake_minimum_required(VERSION 3.16)\nproject(t C)\nadd_executable(matrixchat main.c)\n");
  put(work + "/.gitignore", "/build/\n");
  put(work + "/setup.sh", "");
  version("1");
  sh(g + "init -q -b feature && " + g + "add . && " + g + "commit -qm one");
  sh("git clone -q --bare " + work + " " + origin + " && git clone -q -b feature " + origin + " " + repo);
  sh("cmake -S " + repo + " -B " + repo + "/build >/dev/null && cmake --build " + repo + "/build >/dev/null");
  sh("cp " + repo + "/build/matrixchat " + exe);
  Install in;
  in.repo = repo;
  in.branch = in.upstream = "feature";
  in.remote = "origin";
  in.commit = out_of("git -C " + repo + " rev-parse HEAD");
  save_install(data, in);
  CHECK(load_install(data, exe).branch == "feature");
  CHECK(load_install(root, repo + "/build/matrixchat").branch == "feature");

  bool installed = false;
  Updater u;
  u.init(data, exe);
  u.check();
  CHECK(wait_for(u, installed).empty());

  // Another branch moving on is not an update for this install.
  sh(g + "checkout -qb other");
  version("other");
  sh(g + "commit -qam other && " + g + "push -q " + origin + " other && " + g + "checkout -q feature");
  u.check();
  CHECK(wait_for(u, installed).empty());

  version("2");
  sh(g + "commit -qam two && " + g + "push -q " + origin + " feature");
  u.check();
  CHECK(wait_for(u, installed).find("/update") != std::string::npos);
  CHECK(out_of(exe) == "matrixchat 1");  // checking never installs

  put(repo + "/setup.sh", "local change");
  CHECK(u.start().empty());
  CHECK(wait_for(u, installed).find("local changes") != std::string::npos && !installed);
  sh("git -C " + repo + " checkout -q setup.sh");

  CHECK(u.start().empty());
  wait_for(u, installed);
  CHECK(installed);
  CHECK(out_of(exe) == "matrixchat 2");
  CHECK(out_of(exe + ".previous") == "matrixchat 1");
  Install now = load_install(data, exe);
  CHECK(now.previous == in.commit && now.commit != in.commit);

  // A broken update leaves the working version in place.
  put(work + "/main.c", "this does not compile\n");
  sh(g + "commit -qam broken && " + g + "push -q " + origin + " feature");
  Updater v;
  v.init(data, exe);
  CHECK(v.start().empty());
  CHECK(wait_for(v, installed).find("build failed") != std::string::npos && !installed);
  CHECK(out_of(exe) == "matrixchat 2");
  CHECK(out_of("git -C " + repo + " rev-parse HEAD") == now.commit);

  CHECK(v.rollback().empty());
  CHECK(out_of(exe) == "matrixchat 1");
  CHECK(out_of("git -C " + repo + " rev-parse HEAD") == in.commit);
  fs::remove_all(root);
}

static void test_prebuilt(const std::string &dir) {
  std::string h(64, 'a'), c(40, 'b');
  auto row = [&](const std::string &gpu, const std::string &level, const std::string &needs) {
    return "build " + gpu + " " + level + " dan-" + gpu + "-" + level + ".gz 10 " + h + " " + needs + "\n";
  };
  std::string head = "dan-prebuilt 1\ncommit " + c + "\nglibc 2.35\n";
  Manifest m;
  CHECK(parse_manifest(head + row("off", "x64", "-") + row("off", "avx", "avx") + row("off", "avx2", "avx,avx2") +
                           row("off", "avx512", "avx,avx2,avx512f") + row("vulkan", "x64", "-"), m));
  auto pick = [&](const std::string &gpu, const std::string &flags) {
    const Prebuilt *b = pick_prebuilt(m, gpu, flags);
    return b ? b->gpu + " " + b->level : std::string("none");
  };
  CHECK(pick("off", " sse sse2") == "off x64");
  CHECK(pick("off", " avx avx512f") == "off avx");
  CHECK(pick("off", "\tavx2 avx") == "off avx2");
  CHECK(pick("off", "avx avx2 avx512f") == "off avx512");
  CHECK(pick("vulkan", "avx avx2") == "vulkan x64");
  CHECK(pick("cuda", "avx") == "none");
  CHECK(!parse_manifest(head + "build off x64 ../evil.gz 10 " + h + " -\n", m));
  CHECK(!parse_manifest(head + "build off x64 a.gz 10 abc -\n", m));
  CHECK(!parse_manifest("other\n" + head, m));
  CHECK(version_at_least("2.39", "2.35") && version_at_least("2.35", "2.35") && !version_at_least("2.31", "2.35"));
  CHECK(!version_at_least("", "2.35"));
  CHECK(release_remote("https://github.com/HyperEscanorSimp/DANnshit.git"));
  CHECK(release_remote("git@github.com:HyperEscanorSimp/DANnshit.git"));
  CHECK(release_remote("https://me@github.com/HyperEscanorSimp/DANnshit"));
  CHECK(!release_remote("https://github.com/someone/DANnshit"));
  CHECK(!release_remote("https://evil.example/x@github.com/HyperEscanorSimp/DANnshit"));
  CHECK(release_url(c) == "https://github.com/hyperescanorsimp/dannshit/releases/download/dan-" + c + "/");
  CHECK(release_running("{\"total_count\": 1, \"workflow_runs\": [{\"status\": \"in_progress\", \"conclusion\": null}]}") == 1);
  CHECK(release_running("{\"total_count\":1,\"workflow_runs\":[{\"status\":\"completed\",\"conclusion\":\"success\"}]}") == 2);
  CHECK(release_running("{\"total_count\":1,\"workflow_runs\":[{\"status\":\"completed\"}]}") == 0);
  CHECK(release_running("{\n  \"total_count\": 0,\n  \"workflow_runs\": []\n}") == 0);
  CHECK(release_running("{\"message\": \"API rate limit exceeded\", \"status\": \"403\"}") == -1);
  std::string flow = "on:\n  push:\n    branches: [main, cursor/x]\n";
  CHECK(release_branch(flow, "main") && release_branch(flow, "cursor/x"));
  CHECK(!release_branch(flow, "mai") && !release_branch("", "main"));

#if defined(__linux__) && defined(__x86_64__)
  namespace fs = std::filesystem;
  if (std::system("command -v curl >/dev/null") != 0) return;
  std::string root = dir + "/pre", origin = root + "/origin", work = root + "/work", repo = root + "/repo",
              data = root + "/data", exe = root + "/bin/matrixchat", rel = root + "/rel";
  for (auto &d : {work, data, root + "/bin", rel}) fs::create_directories(d);
  std::string g = "git -c user.name=t -c user.email=t@t -C " + work + " ";
  auto source = [&](const std::string &v) {
    put(work + "/main.c", "#include <stdio.h>\nint main(void){puts(\"matrixchat " + v + "\");return 0;}\n");
  };
  put(work + "/CMakeLists.txt", "cmake_minimum_required(VERSION 3.16)\nproject(t C)\nadd_executable(matrixchat main.c)\n");
  put(work + "/.gitignore", "/build/\n");
  source("1");
  sh(g + "init -q -b feature && " + g + "add . && " + g + "commit -qm one");
  sh("git clone -q --bare " + work + " " + origin + " && git clone -q -b feature " + origin + " " + repo);
  sh("cmake -S " + repo + " -B " + repo + "/build >/dev/null && cmake --build " + repo + "/build >/dev/null");
  sh("cp " + repo + "/build/matrixchat " + exe);
  Install in;
  in.repo = repo, in.branch = in.upstream = "feature", in.remote = "origin";
  in.commit = out_of("git -C " + repo + " rev-parse HEAD");
  save_install(data, in);
  put(data + "/config", "kept");

  auto next = [&](const std::string &v) {
    source(v);
    sh(g + "commit -qam " + v + " && " + g + "push -q " + origin + " feature");
    return out_of("git -C " + work + " rev-parse HEAD");
  };
  // Publishes a release for `commit` and returns its folder.
  auto publish = [&](const std::string &commit, const std::string &says, const std::string &glibc = "2.17", const std::string &body = "") {
    std::string d = rel + "/dan-" + commit, list = "dan-prebuilt 1\ncommit " + says + "\nglibc " + glibc + "\n";
    fs::create_directories(d);
    for (std::string gpu : {"off", "vulkan"}) {
      std::string f = "dan-" + gpu + ".gz";
      put(root + "/bin.sh", body.empty() ? "#!/bin/sh\necho matrixchat prebuilt-" + gpu + "\n" : body);
      sh("gzip -n -c " + root + "/bin.sh > " + d + "/" + f);
      list += "build " + gpu + " x64 " + f + " " + std::to_string(fs::file_size(d + "/" + f)) + " " + file_sha256(d + "/" + f) + " -\n";
    }
    put(d + "/manifest.txt", list);
    return d;
  };
  int wait = 0;
  auto update = [&](const std::string &gpu = "", const std::string &rebuild = "") {
    Updater u;
    bool installed = false;
    u.init(data, exe);
    u.set_gpu(gpu);
    u.set_releases("file://" + rel, wait, 100);
    CHECK((rebuild.empty() ? u.start() : u.rebuild(rebuild)).empty());
    wait_for(u, installed);
    CHECK(installed);
    CHECK(!fs::exists(data + "/prebuilt") && !fs::exists(exe + ".download"));
    return out_of(exe);
  };
  auto logged = [&](const std::string &s) { return get(data + "/update.log").find(s) != std::string::npos; };

  std::string v = next("2");
  publish(v, v);
  CHECK(update() == "matrixchat prebuilt-off");
  CHECK(!logged("cmake") && out_of(exe + ".previous") == "matrixchat 1");
  CHECK(load_install(data, exe).commit == v && out_of("git -C " + repo + " rev-parse HEAD") == v);
  {
    Updater u;
    u.init(data, exe);
    CHECK(u.rollback().empty());
    CHECK(out_of(exe) == "matrixchat 1" && out_of("git -C " + repo + " rev-parse HEAD") == in.commit);
  }
  CHECK(update() == "matrixchat prebuilt-off");
  CHECK(update("", "vulkan") == "matrixchat prebuilt-vulkan");

  // Every problem with a release falls back to building from source.
  auto fallback = [&](const std::string &name, const std::string &why, const std::string &gpu = "") {
    CHECK(update(gpu) == "matrixchat " + name);
    CHECK(logged(why) && logged("cmake --build"));
  };
  next("3");
  fallback("3", "no prebuilt update is published");
  v = next("4");
  std::string d = publish(v, v);
  put(d + "/manifest.txt", "<html>not found</html>");
  fallback("4", "could not be read");
  v = next("5");
  d = publish(v, v);
  put(d + "/dan-off.gz", "short");
  fallback("5", "SHA-256");
  v = next("6");
  publish(v, in.commit);
  fallback("6", "another version");
  v = next("7");
  d = publish(v, v);
  {
    std::fstream f(d + "/dan-off.gz", std::ios::in | std::ios::out | std::ios::binary);
    f.seekp(5);
    f.put('\x7f');
  }
  fallback("7", "SHA-256");
  v = next("8");
  publish(v, v, "99.0");
  fallback("8", "glibc 99.0");
  v = next("9");
  publish(v, v, "2.17", "#!/bin/sh\nexit 1\n");
  fallback("9", "did not start");
  // A Vulkan copy keeps Vulkan when it falls back, even if the build folder was set up without it.
  next("10");
  fallback("10", "no prebuilt update", "vulkan");
  CHECK(logged("-DMATRIXCHAT_GPU=vulkan"));

  // A release that appears while DAN waits is used.
  v = next("11");
  d = publish(v, v);
  fs::rename(d, root + "/later");
  wait = 20000;
  std::thread later([&] {
    for (int i = 0; i < 200 && !logged("Waiting for GitHub"); i++) usleep(50000);
    fs::rename(root + "/later", d);
  });
  CHECK(update() == "matrixchat prebuilt-off");
  later.join();
  CHECK(logged("Waiting for GitHub") && !logged("cmake"));
  // A release that never appears ends in a source build.
  wait = 300;
  next("12");
  fallback("12", "no prebuilt update is published");
  CHECK(logged("Waiting for GitHub"));
  // So does a newer push, which cancels GitHub's build.
  wait = 20000;
  next("13");
  put(data + "/update.log", "");
  std::thread newer([&] {
    for (int i = 0; i < 200 && !logged("Waiting for GitHub"); i++) usleep(50000);
    next("14");
  });
  fallback("13", "A newer version was pushed");
  newer.join();
  CHECK(get(data + "/config") == "kept");
  fs::remove_all(root);
#endif
}

static void test_guess() {
  std::vector<int32_t> chat, out;
  for (int i = 0; i < 40; i++) chat.push_back(100 + i);
  TokenGuess g(8);
  g.next(chat, 7, 8, out);
  CHECK(out.empty());
  for (int i = 0; i < 5; i++) chat.push_back(100 + i);
  g.next(chat, 105, 8, out);
  CHECK(out.empty());  // too short a match
  for (int i = 5; i < 9; i++) chat.push_back(100 + i);
  g.next(chat, 109, 8, out);
  CHECK(out.size() == 6 && out[0] == 110 && out[5] == 115);
  g.next(chat, 109, 2, out);
  CHECK(out.size() == 2);
  g.result(6, 6, 0.2, 0.1);
  g.next(chat, 109, 20, out);
  CHECK(out.size() == 8);
  g.result(8, 0, 0.2, 0.1);
  g.next(chat, 109, 8, out);
  CHECK(out.empty());
  TokenGuess off(0);
  off.next(chat, 109, 8, out);
  CHECK(out.empty());
}

static void test_todo() {
  std::string src = "Game plan\n\nTo-do:\n1. Create a player class\n2. Add WASD movement\n3. Add jumping\n\nChange log:\n";
  Plan p = parse_plan(src);
  CHECK(p.items.size() == 3 && p.next()->num == 1 && p.text() == src);
  CHECK(p.intro() == "Game plan\n\nTo-do:");
  log_done(p, *p.next(), "01_create_player_class.py", "2026-12-27 09:00");
  p = parse_plan(p.text());
  CHECK(p.next()->num == 2);
  std::string log = p.text().substr(p.text().find("Change log:"));
  auto keeps_log = [&](const Plan &q) { return q.text().substr(q.text().find("Change log:")) == log; };

  std::string m;
  CHECK(apply_todo_edit(p, "NONE", m) == TodoEdit::None);
  CHECK(apply_todo_edit(p, "ADD Add a follow camera", m) == TodoEdit::Applied);
  CHECK(p.find(4) && p.find(4)->text == "Add a follow camera" && keeps_log(p));
  CHECK(apply_todo_edit(p, "CHANGE 3 Add jumping and gravity", m) == TodoEdit::Applied);
  CHECK(p.find(3)->text == "Add jumping and gravity" && keeps_log(p));
  CHECK(apply_todo_edit(p, "REMOVE 2", m) == TodoEdit::Applied);
  CHECK(!p.find(2) && p.next()->num == 3 && keeps_log(p));

  std::string before = p.text();
  for (const char *bad : {"ADD", "ADD 5", "ADD 5.", "ADD to-do 6", "ADD one and two", "ADD Adding two tasks",
                          "ADD Add jumping and gravity", "CHANGE 1 Something else entirely", "REMOVE 1", "REMOVE 9",
                          "CHANGE 3 12", "ADD Wall collisions\nREMOVE 3", "Delete everything", "ADD Change log", "ADD Add follow camera", "ADD 7. Add a follow camera.",
                          "CHANGE 3 Bake a chocolate cake", "REMOVE 3 please", "ADD Implement mouse look\nThis helps.",
                          "ADD <new to-do>"})
    CHECK(apply_todo_edit(p, bad, m) == TodoEdit::Rejected);
  CHECK(apply_todo_edit(p, "CHANGE 3 jumping and gravity", m) == TodoEdit::None);
  CHECK(apply_todo_edit(p, "NONE\n\nThe list is fine.", m) == TodoEdit::None);
  CHECK(p.text() == before);

  Plan one = parse_plan("1. Only remaining item\n");
  CHECK(apply_todo_edit(one, "REMOVE 1", m) == TodoEdit::Rejected);
  log_done(one, one.items[0], "x.py", "now");
  one = parse_plan(one.text());
  CHECK(!one.next() && one.text().find("Change log:") != std::string::npos);

  Plan old = parse_plan("1. First thing\n2. Second thing\n3. Third thing\n## Changelog\n1\n- To do: task 2\n");
  CHECK(old.find(1)->done && !old.find(2)->done && old.next()->num == 2);

  TodoItem it;
  it.num = 3;
  it.text = "Add jumping and gravity.";
  CHECK(todo_filename(it, ".py") == "03_add_jumping_gravity.py");
  CHECK(todo_output("Here:\n```python\nprint('hi')\n```\nDone.") == "print('hi')\n");
  CHECK(!check_todo_output("# To-do 3: Add jumping and gravity.\n", it).empty());
  CHECK(!check_todo_output("3\n", it).empty());
  CHECK(check_todo_output("def jump(player):\n    player.velocity_y = 8.0\n    player.on_ground = False\n", it).empty());
}

static void test_switch_model() {
  std::vector<std::string> m = {"/m/LFM3-1.7B-Q4_K_M.gguf", "/m/Qwen3.5-0.8B-Q4_K_M.gguf", "/m/Qwen3.5-2B-Q4_K_M.gguf"};
  std::string e;
  CHECK(find_model(m, "2", e) == 1);
  CHECK(find_model(m, "model 3", e) == 2);
  CHECK(find_model(m, "lfm3", e) == 0);
  CHECK(find_model(m, "Qwen3.5-2B-Q4_K_M.gguf", e) == 2);
  CHECK(find_model(m, "qwen 2b", e) == 2);
  CHECK(find_model(m, "qwen", e) == -1 && e.find("Several") != std::string::npos);
  CHECK(find_model(m, "llama", e) == -1);
  CHECK(find_model(m, "9", e) == -1);
  CHECK(find_model(m, "/tmp/LFM3-1.7B-Q4_K_M.gguf", e) == -1);
  CHECK(mentioned_model(m, "Switch back to the LFM3 model.", m[1]) == 0);
  CHECK(mentioned_model(m, "switch to the Qwen model", m[0]) == -1);
  CHECK(mentioned_model(m, "switch to Qwen 2B", m[0]) == 2);
  CHECK(mentioned_model(m, "switch to Llama", m[0]) == -1);
  CHECK(names_missing_model(m, "Switch to the Llama model."));
  CHECK(!names_missing_model(m, "switch to the Qwen model."));
  CHECK(!names_missing_model(m, "switch to a smaller model"));
  CHECK(!names_missing_model(m, "switch to model 2"));
  CHECK(asks_model_switch("switch to the Qwen model.", m));
  CHECK(!asks_model_switch("Which command do I use to switch models?", m));
  CHECK(asks_model_switch("Switch to Qwen", m));
  CHECK(asks_model_switch("Can you change the model to LFM3?", m));
  CHECK(!asks_model_switch("What is the weather today?", m));
  CHECK(!asks_model_switch("Tell me about Qwen", m));
  ToolCall c{kSwitchModel, {{"model", "2"}}};
  CHECK(!plan_action(c).error.empty());
  Action a;
  a.tool = kSwitchModel, a.a = m[1];
  CHECK(run_action(a).rfind("Error: ", 0) == 0);
  Task t;
  t.approved.push_back(action_key(a));
  CHECK(!is_approved(t, a));
  CHECK(tools_json().find(kSwitchModel) == std::string::npos);
  CHECK(tools_json(kTaskToolOn).find(kSwitchModel) == std::string::npos);
  CHECK(tools_json(kModelToolOn).find(kSwitchModel) != std::string::npos);
  ToolCall p;
  CHECK(parse_tool_call("{\"name\": \"switch_model\", \"arguments\": {\"model\": 2}}", p) && p.args["model"] == "2");
}

static void test_done_actions() {
  DoneActions d;
  ToolCall c{"write_file", {{"path", "a.txt"}, {"content", "hi"}}};
  Action a;
  a.tool = "write_file", a.a = "/h/a.txt", a.b = "hi", a.summary = "Create";
  CHECK(!d.find(c, a));
  d.add(c, a, "Wrote");
  Action again = a;
  again.summary = "Overwrite";
  CHECK(d.find({"write_file", {{"path", "/h/a.txt"}, {"content", "hi"}}}, again));
  CHECK(*d.find(c, again) == "Wrote");
  Action other = a;
  other.b = "bye";
  CHECK(!d.find({"write_file", {{"path", "a.txt"}, {"content", "bye"}}}, other));
}

static void test_edit_tool(const std::string &dir) {
  Tasks ts;
  std::filesystem::create_directories(dir + "/et");
  ts.load(dir + "/et");
  std::string err;
  time_t now = 1000000;
  int id = ts.add("every 30m Remind me to drink water", now, err);
  Task *t = ts.find(id);
  t->approved.push_back("k");
  auto plan = [&](const std::string &n, const std::string &p, const std::string &sc) {
    return ts.plan_edit({kEditTask, {{"task", n}, {"prompt", p}, {"schedule", sc}}});
  };
  Action a = plan("1", "", "every 2 hours");
  CHECK(a.error.empty() && a.c == "every 2h" && a.b.empty());
  CHECK(a.summary.find("Current schedule: every 30m") != std::string::npos);
  CHECK(a.summary.find("New schedule: every 2h") != std::string::npos);
  CHECK(t->every == 1800);
  t->approved.push_back(action_key(a));
  CHECK(!is_approved(*t, a));
  CHECK(run_action(a).rfind("Error: ", 0) == 0);
  CHECK(!plan_action({kEditTask, {{"task", "1"}, {"prompt", "x"}}}).error.empty());
  ts.enqueue(id, {kEditTask, {{"task", "1"}, {"prompt", "x"}}});
  CHECK(ts.queue.empty());
  CHECK(ts.apply_edit(a, now).rfind("Updated task 1", 0) == 0);
  CHECK(t->every == 7200 && t->approved.size() == 2);
  CHECK(ts.apply_edit(a, now).rfind("Error: ", 0) == 0);

  CHECK(plan("task 1", "", "daily at 9am").c == "at 09:00");
  CHECK(plan("#1", "", "at 7:30 pm").c == "at 19:30");
  CHECK(plan("1", "", "hourly").c == "every 1h");
  CHECK(!plan("1", "", "sometimes").error.empty());
  CHECK(!plan("1", "", "every 10s").error.empty());
  CHECK(!plan("9", "x", "").error.empty());
  CHECK(!plan("1", "Remind me to drink water", "every 2h").error.empty());

  Action b = plan("1", "Remind me to stretch", "at 08:15");
  CHECK(b.error.empty() && b.summary.find("New prompt:\nRemind me to stretch") != std::string::npos);
  CHECK(b.summary.find("standing approvals will be cleared") != std::string::npos);
  ts.enqueue(id, {"list_files", {{"path", "."}}});
  CHECK(ts.apply_edit(b, now).rfind("Updated task 1", 0) == 0);
  CHECK(t->prompt == "Remind me to stretch" && t->at == 495 && t->every == 0);
  CHECK(t->approved.empty() && ts.queue.empty());

  CHECK(about_tasks("Change task 1 to run hourly", ts.list));
  CHECK(!about_tasks("What is the weather?", ts.list));
  CHECK(!about_tasks("Change task 1", {}));
  CHECK(asks_change("Make the water reminder happen every 2 hours."));
  CHECK(!asks_change("What tasks do I have?"));
  CHECK(tools_json().find(kEditTask) == std::string::npos);
  CHECK(tools_json(kTaskToolOn).find(kEditTask) != std::string::npos);
  ChatTemplate ct("", "", "<s>", "</s>", "chatml");
  Message u{Role::User, "Hi", 0, ""};
  CHECK(join(ct.render("S", {&u}, true, false)).find(kEditTask) == std::string::npos);
  CHECK(join(ct.render("S", {&u}, true, false, kTaskToolOn)).find(kEditTask) != std::string::npos);
  ToolCall c;
  CHECK(parse_tool_call("{\"name\": \"edit_task\", \"arguments\": {\"task\": 1, \"schedule\": \"every 1h\"}}", c));
  CHECK(c.name == kEditTask && c.args["task"] == "1");
}

static void test_peers(const std::string &dir) {
  std::string key;
  for (int i = 0; i < 32; i++) key += (char)i;
  std::string nonce = from_hex("000000000000004a00000000");
  std::string plain = "Ladies and Gentlemen of the class of '99: If I could offer you only one tip for the future, sunscreen would be it.";
  CHECK(to_hex(chacha20(key, nonce, 1, plain)).rfind("6e2e359a2568f98041ba0728dd0d6981", 0) == 0);
  std::string box = seal(key, "hello"), out;
  CHECK(box.find("hello") == std::string::npos);
  CHECK(unseal(key, box, out) && out == "hello");
  box[20] ^= 1;
  CHECK(!unseal(key, box, out));

  std::filesystem::create_directories(dir + "/p1");
  Peers a;
  a.load(dir + "/p1");
  CHECK(!a.start("local", 18766).empty());
  a.set_code("shared-access-code-123");
  CHECK(a.start("local", 18766).empty());
  CHECK(a.allowed("127.0.0.1") && !a.allowed("10.0.0.1"));
  std::atomic<bool> fin{false};
  bool ok = false, bad = true;
  std::string rep, err, rep2, err2;
  std::thread t([&] {
    ok = peer_call(a.key, "127.0.0.1", 18766, "ping", rep, err);
    bad = peer_call(std::string(32, 'x'), "127.0.0.1", 18766, "ping", rep2, err2);
    fin = true;
  });
  while (!fin) {
    a.poll([](const std::string &r, const std::string &) { return "echo " + r; });
    usleep(2000);
  }
  t.join();
  CHECK(ok && rep == "echo ping");
  CHECK(!bad && !err2.empty());
  a.save();
  Peers b;
  b.load(dir + "/p1");
  CHECK(b.key == a.key && b.port == 18766);
}

static void test_web() {
  CHECK(web_query("search the web for linux mint") == "linux mint");
  CHECK(web_query("Search in Brave for Elden Ring boss tips") == "Elden Ring boss tips");
  CHECK(web_query("search on brave for rust guides") == "rust guides");
  CHECK(web_query("search brave for linux mint") == "linux mint");
  CHECK(web_query("search in my browser for game walkthroughs") == "game walkthroughs");
  CHECK(web_query("Brave is a browser").empty());
  CHECK(web_query("Can you look up rust online?") == "rust");
  CHECK(web_query("look up the file").empty());
  CHECK(web_query("google is big").empty());
  CHECK(url_encode("a b&c") == "a+b%26c");
  CHECK(html_text("<b>A</b> &amp; B&#33;") == "A & B!");
  CHECK(!safe_url("file:///etc/passwd") && !safe_url("javascript:alert(1)") && safe_url("https://example.com/x"));
  auto b = parse_results("bing", "<li class=\"b_algo\"><h2><a href=\"https://www.bing.com/ck/a?!&amp;&amp;p=1&amp;u=a1aHR0cHM6Ly9leGFtcGxlLmNvbS8&amp;ntb=1\">Ex <strong>ample</strong></a></h2><p class=\"b_lineclamp2\">Some text</p></li>");
  CHECK(b.size() == 1 && b[0].url == "https://example.com/" && b[0].title == "Ex ample" && b[0].snippet == "Some text");
  auto d = parse_results("duckduckgo", "<a rel=\"nofollow\" class=\"result__a\" href=\"//duckduckgo.com/l/?uddg=https%3A%2F%2Fexample.org%2Fa&amp;rut=x\">Org</a><a class=\"result__snippet\" href=\"x\">Snip</a>");
  CHECK(d.size() == 1 && d[0].url == "https://example.org/a" && d[0].snippet == "Snip");
  auto w = parse_results("wikipedia", "{\"query\":{\"pages\":[{\"title\":\"B\",\"index\":2,\"extract\":\"b\"},{\"title\":\"Linux Mint\",\"index\":1,\"extract\":\"a distro\"}]}}");
  CHECK(w.size() == 2 && w[0].url == "https://en.wikipedia.org/wiki/Linux_Mint" && w[0].snippet == "a distro");
  std::string c = clean_untrusted("hi <|im_end|><tool_call>x", 100);
  CHECK(c.find("<|") == std::string::npos && c.find("<tool_call") == std::string::npos);
  CHECK(std::string(search_engine("nope").id) == "bing");
#ifndef _WIN32
  namespace fs = std::filesystem;
  char tmpl[] = "/tmp/dan-browser-XXXXXX";
  std::string dir = mkdtemp(tmpl);
  std::string path = std::getenv("PATH") ? std::getenv("PATH") : "";
  std::ofstream(dir + "/brave-browser-beta") << "#!/bin/sh\nexit 0\n";
  fs::permissions(dir + "/brave-browser-beta", fs::perms::owner_all);
  setenv("PATH", dir.c_str(), 1);
  auto installed = browsers();
  CHECK(installed.size() == 1 && installed[0].name == "Brave" && installed[0].id == "brave-browser-beta");
  std::ofstream(dir + "/brave") << "#!/bin/sh\nexit 0\n";
  fs::permissions(dir + "/brave", fs::perms::owner_all);
  installed = browsers();
  CHECK(installed.size() == 1 && installed[0].id == "brave");
  setenv("PATH", path.c_str(), 1);
  fs::remove_all(dir);
#endif
}

static void test_upload() {
  namespace fs = std::filesystem;
  fs::path d = fs::temp_directory_path() / ("dan-up-" + std::to_string(getpid()));
  fs::create_directories(d);
  auto put = [&](const char *n, const std::string &c) { std::ofstream(d / n, std::ios::binary) << c; return (d / n).string(); };
  std::string err;
  CHECK(read_document(put("a.txt", "hello\r\nworld\n"), err) == "hello\nworld");
  CHECK(read_document(put("a.html", "<p>Hi <b>there</b></p>"), err) == "Hi there");
  CHECK(read_document(put("b.bin", std::string(100, '\0')), err).empty() && !err.empty());
  std::string pdf = "%PDF-1.4\n1 0 obj\n<< >>\nstream\nBT /F1 12 Tf (Hello \\(PDF\\)) Tj ET\nendstream\nendobj\n";
  CHECK(read_document(put("a.pdf", pdf), err) == "Hello (PDF)");
  CHECK(upload_kind("x.PNG") == UploadKind::Image);
  CHECK(uri_path("file:///tmp/a%20b.txt\r") == "/tmp/a b.txt");
  CHECK(upload_request("upload " + (d / "a.txt").string()) == (d / "a.txt").string());
  CHECK(upload_request("upload the photos").empty());
  fs::remove_all(d);
}

static void test_voice() {
  CHECK(speakable("**Hi** there\nSee https://x.com/a now") == "Hi there. See a link now");
  CHECK(voice_listens("LFM3-Audio-2B-Q4_K_M.gguf") && voice_speaks("LFM3-Audio-2B-Q4_K_M.gguf"));
  CHECK(!voice_listens("Kokoro-82M-F32.gguf") && voice_speaks("Kokoro-82M-F32.gguf"));
  CHECK(!voice_speaks("Qwen3-ASR-0.6B-Q8_0.gguf"));
  std::vector<VisionModel> models{{"Kokoro-82M-F32.gguf", "kokoro-proj"}, {"LFM3-Audio-2B-Q4_K_M.gguf", "lfm-proj"},
                                {"Qwen3-ASR-0.6B-Q8_0.gguf", "asr-proj"}};
  CHECK(select_voice_model(models, models[1].path, models[0].path, true).path == models[1].path);
  CHECK(select_voice_model(models, models[1].path, models[0].path, false).path == models[0].path);
  CHECK(select_voice_model(models, models[2].path, models[0].path, true).path == models[2].path);
  CHECK(select_voice_model(models, models[1].path, "", false).path == models[1].path);
  CHECK(select_voice_model({models[0]}, models[0].path, models[0].path, true).path.empty());
  size_t from = 0;
  CHECK(speech_chunk("Use the bow. Then dodge", from, false) == "Use the bow.");
  CHECK(speech_chunk("Use the bow. Then dodge", from, false).empty());
  CHECK(speech_chunk("Use the bow. Then dodge left.", from, true) == "Then dodge left.");
  CHECK(speech_chunk("Use the bow. Then dodge left.", from, true).empty());
  from = 0;
  CHECK(speech_chunk("It costs 3.", from, false).empty() && from == 0);
  CHECK(speech_chunk("It costs 3.5 gold. Go", from, false) == "It costs 3.5 gold.");
  from = 0;
  CHECK(speech_chunk("<think>Secret reasoning. More", from, false).empty() && from == 0);
  CHECK(speech_chunk("<think>Secret reasoning.</think>Run away. Now", from, false) == "Run away.");
  from = 0;
  CHECK(speech_chunk("<tool_call>{\"name\":\"run_command\",\"arguments\":{\"command\":\"echo hi.\"}}", from, false).empty());
  CHECK(speech_chunk("{\"name\":\"run_command\",\"arguments\":{\"command\":\"echo hi.\"}}", from, false).empty());
  CHECK(speech_chunk("[{\"name\":\"run_command\",\"arguments\":{\"command\":\"echo hi.\"}}]", from, false).empty());
  CHECK(from == 0);
  CHECK(speech_chunk("Short unfinished answer", from, false).empty());
  CHECK(speech_chunk("Short unfinished answer", from, true) == "Short unfinished answer");
  from = 0;
  CHECK(speech_chunk("[DAN] Run away.", from, true) == "[DAN] Run away.");
  from = 0;
  std::string long_reply;
  for (int i = 0; i < 40; i++) long_reply += "word ";
  CHECK(speech_chunk(long_reply, from, false).size() <= 160 && from > 0);
  from = 0;
  CHECK(speech_chunk(long_reply + ".", from, true).size() <= 160 && from > 0);
  {
    SpeechJob job;
    std::promise<void> started, canceled;
    auto released = canceled.get_future();
    job.start("", [&] {
      started.set_value();
      released.wait();
      return "Stopped.";
    }, [&] { canceled.set_value(); });
    started.get_future().wait();
    SpeechClip clip;
    CHECK(job.busy() && !job.poll(clip));
    job.cancel();
    job.cancel();
    for (int i = 0; i < 2000 && job.busy(); i++) {
      if (job.poll(clip)) break;
      std::this_thread::sleep_for(std::chrono::milliseconds(1));
    }
    CHECK(!job.busy() && clip.canceled && clip.error == "Stopped.");
    job.start("", [] { return "Speech failed."; }, [] {});
    for (int i = 0; i < 2000 && job.busy(); i++) {
      if (job.poll(clip)) break;
      std::this_thread::sleep_for(std::chrono::milliseconds(1));
    }
    CHECK(!job.busy() && !clip.canceled && clip.error == "Speech failed.");
    job.start("", [] { return std::string(); }, [] {});
    for (int i = 0; i < 2000 && job.busy(); i++) {
      if (job.poll(clip)) break;
      std::this_thread::sleep_for(std::chrono::milliseconds(1));
    }
    CHECK(!job.busy() && !clip.canceled && clip.error.empty());
  }
#ifndef _WIN32
  namespace fs = std::filesystem;
  char tmpl[] = "/tmp/dan-record-XXXXXX";
  std::string dir = mkdtemp(tmpl), wav = dir + "/in.wav";
  std::string path = std::getenv("PATH") ? std::getenv("PATH") : "";
  setenv("PATH", dir.c_str(), 1);
  std::atomic<bool> stop{false};
  bool silent = true;
  CHECK(!record_audio(wav, stop, &silent).empty() && !silent);
  auto recorder = [&](const std::string &body) {
    std::ofstream(dir + "/parecord") << "#!/bin/sh\nfor arg in \"$@\"; do raw=\"$arg\"; done\n" << body;
    fs::permissions(dir + "/parecord", fs::perms::owner_all);
  };
  recorder("exit 1\n");
  CHECK(!record_audio(wav, stop, &silent).empty() && !silent);
  recorder("/usr/bin/head -c 320000 /dev/zero > \"$raw\"\nexec /bin/sleep 5\n");
  CHECK(!record_audio(wav, stop, &silent).empty() && silent);
  CHECK(!fs::exists(wav) && !fs::exists(wav + ".raw"));
  std::string pcm(320000, '\0');
  for (size_t i = 9600; i < 19200; i += 2) pcm[i] = (char)0xb0, pcm[i + 1] = 4;
  std::ofstream(dir + "/speech.raw", std::ios::binary).write(pcm.data(), (std::streamsize)pcm.size());
  recorder("/bin/cat '" + dir + "/speech.raw' > \"$raw\"\nexec /bin/sleep 5\n");
  CHECK(record_audio(wav, stop, &silent).empty() && !silent);
  CHECK(fs::file_size(wav) == pcm.size() + 44 && !fs::exists(wav + ".raw"));
  CHECK(record_audio(wav, stop, &silent, 800).empty() && !silent);
  CHECK(fs::file_size(wav) == 25600 + 44 && !fs::exists(wav + ".raw"));
  setenv("PATH", path.c_str(), 1);
  fs::remove_all(dir);
#endif
}

static void test_imagegen() {
  CHECK(image_request("Generate an image of a red fox.") == "a red fox");
  CHECK(image_request("can you draw me a cat?") == "a cat");
  CHECK(image_request("what is an image").empty());
  CHECK(image_request("draw a cat please") == "cat");
  CHECK(image_request("Draw an owl for me, please!") == "owl");
  Specs s;
  s.ram_total = 16000000000LL, s.ram_free = 12000000000LL, s.disk_free = 100000000000LL, s.cpus = 4, s.avx2 = true;
  CHECK(suggest_image(s) == 0);
  s.cpus = 16;
  CHECK(suggest_image(s) == 1);
}

static void test_upgrade() {
  auto fam = [](const char *n) { return model_family(n); };
  CHECK(fam("LFM3-1.7B-Q4_K_M.gguf").name == "lfm" && fam("LFM3-1.7B-Q4_K_M.gguf").version == std::vector<int>{3});
  CHECK(fam("LFM3-1.7B-Q4_K_M.gguf").variant.empty() && fam("LFM3-1.7B-Q4_K_M.gguf").params == 1.7);
  CHECK(fam("Qwen3.5-0.8B-Q4_K_M.gguf").text() == "Qwen 3.5");
  CHECK(fam("Qwen3VL-4B-Instruct-Q4_K_M.gguf").variant == "vl" && fam("Qwen3-VL-4B-Instruct-GGUF").variant == "vl");
  CHECK(fam("LFM3-VL-2B-QAD-Q4_0.gguf").variant == "vl");
  CHECK(fam("gemma-3-1b-it-Q4_K_M.gguf").text() == "gemma 3" && fam("gemma-4-E2B-it-GGUF").variant.empty());
  CHECK(fam("xai-org_grok-2-GGUF").name == "grok" && newer_in_family(fam("Grok-1-Q4_K_M.gguf"), fam("grok-2-GGUF")));
  CHECK(newer_in_family(fam("Meta-Llama-3.1-8B-Instruct.Q4_K_M.gguf"), fam("Llama-3.2-1B-Instruct-GGUF")));
  CHECK(newer_in_family(fam("qwen2.5-1.5b-instruct-q4_k_m.gguf"), fam("Qwen3-1.7B-Q4_K_M.gguf")));
  CHECK(!newer_in_family(fam("Qwen3-1.7B"), fam("Qwen3.5-4B-MTP-GGUF")) && !newer_in_family(fam("Qwen3-1.7B"), fam("Qwen4-VL-4B")));
  CHECK(!newer_in_family(fam("Qwen3.5-4B"), fam("Qwen3-8B")) && !newer_in_family(fam("LFM3-1.7B"), fam("Qwen4-4B")));
  CHECK(fam("tinyllama-1.1b-chat-v1.0.Q8_0.gguf").name == "tinyllama");
  CHECK(newer_in_family(fam("wan2.1-t2v-1.3b-4step-distill-Q4_K_M.gguf"), fam("FastWan2.2-TI2V-5B-q6_k.gguf")));
  CHECK(newer_in_family(fam("wan2.1-t2v-1.3b-4step-distill-Q4_K_M.gguf"), fam("Wan2.2-T2V-A14B-LowNoise-Q4_K_M.gguf")));
  CHECK(fam("stable-audio-3-small-sfx-q8_0.gguf").text() == "stable-audio 3" && fam("Stable-Audio-3-Medium-GGUF").variant.empty());
  CHECK(fam("stable-diffusion-v1-5-pruned-emaonly-Q4_0.gguf").text() == "Stable Diffusion 1.5");
  CHECK(newer_in_family(fam("sd_turbo-f16-q8_0.gguf"), fam("sd_xl_turbo_1.0.q8_0.gguf")));
  CHECK(newer_in_family(fam("mistral-7b-instruct-v0.2.Q4_K_M.gguf"), fam("Mistral-Small-3.2-24B-Instruct-2506-GGUF")));
  CHECK(fam("Kokoro-82M-F32.gguf").name == "kokoro" && fam("Kokoro-82M-F32.gguf").variant.empty());
  Specs sp;
  sp.ram_total = sp.ram_free = 16000000000LL, sp.disk_free = 100000000000LL, sp.cpus = 4, sp.avx2 = true;
  std::vector<Upgrade> known;
  for (auto &c : video_ladder()) {
    Upgrade u;
    u.name = url_model_name(c.url), u.url = c.url, u.bytes = (int64_t)c.mb * 1000000;
    known.push_back(u);
  }
  std::atomic<bool> stop{false};
  std::string cur = known[0].name;
  UpgradeSearch r = find_upgrades("video", cur, model_family(cur), sp, known, stop);
  CHECK(r.found.size() == 1 && r.found[0].family.text() == "Wan 2.2");
  sp.disk_free = 2000000000LL;
  r = find_upgrades("video", cur, model_family(cur), sp, known, stop);
  CHECK(r.found.empty() && !r.newest.empty());

  std::vector<Upgrade> faster;
  auto add = [&](const char *name, const char *path, int64_t bytes) {
    Upgrade u;
    u.name = name, u.path = path, u.bytes = bytes;
    faster.push_back(u);
  };
  add("LFM3-1.7B-Q4_0.gguf", "/tmp/lfm-q4", 100);
  add("LFM3-1.7B-Q3_K_M.gguf", "/tmp/lfm-q3", 40);
  add("LFM3-1.2B-Q4_0.gguf", "/tmp/lfm-small", 30);
  add("Qwen3.5-0.8B-Q4_0.gguf", "/tmp/qwen", 20);
  add("LFM3-1.7B-Q4_K_M.gguf", "/tmp/lfm-same", 110);
  std::atomic<bool> local{true};
  Faster got = find_faster("LFM3-1.7B-Q4_K_M.gguf", "/tmp/lfm-cur", model_family("LFM3-1.7B-Q4_K_M.gguf"), 120, faster, local);
  CHECK(got.name == "LFM3-1.7B-Q4_0.gguf" && got.path == "/tmp/lfm-q4");
  add("LFM3-1.7B-Q6_K.gguf", "/tmp/lfm-q6", 90);
  got = find_faster("LFM3-1.7B-Q8_0.gguf", "/tmp/lfm-q8", model_family("LFM3-1.7B-Q8_0.gguf"), 200, faster, local);
  CHECK(got.name == "LFM3-1.7B-Q6_K.gguf");
  faster.clear();
  add("spicyboros-7b-2.2-Q4_K_S.gguf", "/tmp/spicy-ks", 3857);
  add("spicyboros-7b-2.2-IQ4_XS.gguf", "/tmp/spicy-iq", 3619);
  std::string spicy = "spicyboros-7b-2.2.Q4_K_M.gguf";
  CHECK(find_faster(spicy, "/tmp/spicy", model_family(spicy), 4081, faster, local).name.empty());
  CHECK(find_faster(spicy, "/tmp/spicy", model_family(spicy), 5000, faster, local).name == "spicyboros-7b-2.2-Q4_K_S.gguf");
  faster.clear();
  add("LFM3-1.7B-Q4_K_M.gguf", "/tmp/lfm-same", 110);
  add("Qwen3.5-2B-Q4_0.gguf", "/tmp/qwen2", 20);
  got = find_faster("LFM3-1.7B-Q4_K_M.gguf", "/tmp/lfm-cur", model_family("LFM3-1.7B-Q4_K_M.gguf"), 110, faster, local);
  CHECK(got.name.empty());
}

static void test_editor() {
  char dir[] = "/tmp/dan-editor-XXXXXX";
  CHECK(mkdtemp(dir) != nullptr);
  std::string f = std::string(dir) + "/a.py";
  std::ofstream(f, std::ios::binary) << "def f():\r\n    return 1\r\n";
  Editor e;
  std::string err;
  CHECK(e.open(f, err) && e.crlf && e.text == "def f():\n    return 1\n" && e.lines() == 3);
  e.move(e.line_end(0), false);
  e.newline();
  e.insert("x = 2");
  CHECK(e.modified() && e.text == "def f():\n    x = 2\n    return 1\n");
  CHECK(e.step_back() && e.step_fwd());
  e.move(e.line_at(1), false);
  e.move(e.text.size(), true);
  e.indent();
  CHECK(e.text == "def f():\n        x = 2\n        return 1\n");
  CHECK(e.step_back());
  CHECK(e.save().empty() && !e.modified());
  std::stringstream o;
  o << std::ifstream(f, std::ios::binary).rdbuf();
  CHECK(o.str() == "def f():\r\n    x = 2\r\n    return 1\r\n");
  e.text = "\tab";
  CHECK(e.col_of(1) == 4 && e.at_col(0, 5) == 2);
  std::ofstream(f + "b", std::ios::binary) << std::string("a\0b", 3);
  CHECK(!e.open(f + "b", err) && !e.open(dir, err));
  CHECK(e.open(f + "new", err) && e.text.empty());
  std::filesystem::remove_all(dir);
  CHECK(code_reply("Sure:\n```py\nreturn 2\n```\n", "    return 1\n") == "    return 2\n");
  CHECK(code_reply("```\nif x:\n    y()\n```", "  z()") == "  if x:\n      y()");
  CHECK(code_reply("```\n  a()\n```", "\n  b()") == "\n  a()");
  CHECK(code_reply("```\n\n```", "a").empty());
  CHECK(code_prompt("a.py", "", "x = 1", "", "fix it").find("x = 1") != std::string::npos);
  CHECK(code_request("Open the code editor") == ".");
  CHECK(code_request("edit the code in ~/app.py") == "~/app.py");
  CHECK(code_request("open main.c in the code editor") == "main.c");
  CHECK(code_request("what is a code editor").empty());
}

static void test_theme() {
  CHECK(theme_request("make it Mario themed") == "Mario");
  CHECK(theme_request("Can you change the theme to a haunted house?") == "haunted house");
  CHECK(theme_request("give DAN an ocean theme") == "ocean");
  CHECK(theme_request("make it casual style").empty() && theme_request("make it shorter").empty());
  CHECK(theme_request("revert the theme") == "\x01revert" && theme_request("reset the theme") == "\x01" "default");
  Theme m = known_theme("Mario");
  CHECK(m.on() && m.font == "pixel" && theme_text(parse_theme(theme_text(m))) == theme_text(m));
  CHECK(!parse_theme("").on() && !parse_theme("junk").on());
  Theme r = read_theme_reply("name: Pirate\nbackground: #101010\ntext: #111111\nfont: serif\nshape: weird\npattern: waves", guess_theme("pirate"));
  CHECK(r.name == "Pirate" && r.font == "serif" && r.pattern == "waves" && r.shape != "weird" && r.fg != 0x111111);
}

static void test_brave() {
  CHECK(scrub_cards("card 4111 1111 1111 1111 ok") == "card [hidden] ok");
  CHECK(scrub_cards("order 12345") == "order 12345");
  Page p = parse_page(R"({"tab":3,"snap":"0123456789abcdef","title":"Shop","url":"https://shop.test/","text":"Hi",
    "items":[{"id":1,"kind":"input","label":"Search","value":"cats"},{"id":2,"kind":"input","label":"Password","value":"leak"},
    {"id":3,"kind":"input","label":"x","value":"leak","secret":true},{"id":4,"kind":"button","label":"Sign in"},
    {"id":5,"kind":"select","label":"Size","value":"S","options":["S","L"]}]})");
  CHECK(p.error.empty() && p.items.size() == 5 && p.items[0].value == "cats");
  CHECK(p.items[1].secret && p.items[1].value.empty() && p.items[2].value.empty());
  CHECK(page_listing(p, 2000).find("leak") == std::string::npos);
  CHECK(find_item(p, "4") == 3 && find_item(p, "the sign in button") == 3 && find_item(p, "nothing") < 0);
  CHECK(!parse_page("{}").error.empty());
  CHECK(page_request("What is on this page?", false) == 1);
  CHECK(page_request("Click Sign in on this page", false) == 2);
  CHECK(page_request("click sign in", true) == 2 && page_request("click sign in", false) == 0);
  CHECK(page_request("How are you?", true) == 0);
  std::string op, t, v;
  CHECK(page_guess(p, "type hello into the search field on this page", op, t, v) && op == "type" && v == "hello" && find_item(p, t) == 0);
  CHECK(page_guess(p, "select L", op, t, v) && op == "select" && t == "5");
  CHECK(brave_request("Install the Brave extension.") == "install");

  std::string dir = "/tmp/dan-brave-" + std::to_string(getpid());
  std::filesystem::create_directories(dir);
  CHECK(write_extension(dir + "/ext").empty() && std::filesystem::exists(dir + "/ext/manifest.json"));
  Brave b;
  b.load(dir);
  std::string code = b.pair();
  code.erase(4, 1);
  std::string origin = "chrome-extension://" + std::string(32, 'a'), n = std::string(32, '1');
  auto mac = [](const std::string &k, const std::string &m) { return to_hex(hmac_sha256(k, m)); };
  int st = 0;
  b.handle("{\"op\":\"pair\",\"n\":\"" + n + "\",\"s\":\"" + mac("WRONGONE", "dan-pair|" + n) + "\"}", origin, st);
  CHECK(st == 403 && !b.paired());
  std::string pr = "{\"op\":\"pair\",\"n\":\"" + n + "\",\"s\":\"" + mac(code, "dan-pair|" + n) + "\"}";
  b.handle(pr, "https://evil.test", st);
  CHECK(st == 403);
  std::string r = b.handle(pr, origin, st);
  CHECK(st == 200 && b.paired());
  b.handle(pr, origin, st);
  CHECK(st == 403);
  std::string key;
  std::ifstream(dir + "/brave") >> key;
  key = from_hex(key);
  std::string now = std::to_string(time(nullptr)), body = "{\\\"op\\\":\\\"poll\\\",\\\"hello\\\":true}";
  std::string req = "{\"n\":\"" + n + "\",\"t\":" + now + ",\"b\":\"" + body + "\",\"s\":\"" +
                    mac(key, "dan-req|" + n + "|" + now + "|{\"op\":\"poll\",\"hello\":true}") + "\"}";
  b.handle(req, "chrome-extension://" + std::string(32, 'b'), st);
  CHECK(st == 403);
  b.handle(req, origin, st);
  CHECK(st == 200 && b.connected());
  b.handle(req, origin, st);
  CHECK(st == 403);
  b.unpair();
  CHECK(!b.paired() && !std::filesystem::exists(dir + "/brave"));
  std::filesystem::remove_all(dir);
}

static void test_persona() {
  std::string dir = "/tmp/dan-persona-" + std::to_string(getpid());
  Persona p;
  p.name = "Ivy", p.desc = "A cheerful baker.", p.look = "Red hair and a white apron.";
  save_persona(dir, 2, p);
  std::ofstream(persona_picture(dir, 2)) << "x";
  Persona q = load_persona(dir, 2);
  CHECK(q.name == "Ivy" && q.desc == p.desc && q.look == p.look);
  CHECK(load_persona(dir, 3).empty());
  std::string reply = "She grins. [Note: hair: wet] [Note: place: the porch]";
  CHECK(scene_notes({reply, "Much better. [Note: Hair: dry]"}) == "place: the porch; Hair: dry");
  strip_notes(reply);
  CHECK(reply == "She grins.");
  std::string partial = "Hi [No";
  strip_notes(partial, true);
  CHECK(partial == "Hi");
  std::string s = persona_prompt(q);
  CHECK(s.find("You are Ivy.") != std::string::npos && s.find("cheerful baker") != std::string::npos && s.find("white apron") != std::string::npos);
  CHECK(persona_portrait(q).find("an adult character named Ivy. A cheerful baker. Detailed") != std::string::npos);
  CHECK(s.find("is a child") == std::string::npos);
  CHECK(style_prompt(q, "Nick").find("live scene") != std::string::npos);
  Persona texting = q;
  texting.style = "text";
  save_persona(dir, 4, texting);
  CHECK(load_persona(dir, 4).style == "text" && style_prompt(texting, "Nick").find("texting") != std::string::npos);
  CHECK(persona_prompt(texting).find("*I smile*") == std::string::npos);
  q.gender = "male", q.age = "12";
  save_persona(dir, 2, q);
  Persona young = load_persona(dir, 2);
  CHECK(persona_prompt(young).find("Your gender: male.") != std::string::npos);
  CHECK(persona_prompt(young).find("is a child") != std::string::npos && !trait_allowed(young, "flirty"));
  CHECK(persona_portrait(young).find("male character named Ivy, 12 years old") != std::string::npos);
  CHECK(persona_portrait(young).find("Head and shoulders") != std::string::npos);
  Persona kid;
  kid.name = "Sam", kid.desc = "A six year old who likes drawing.";
  CHECK(persona_prompt(kid).find("is a child") != std::string::npos);
  kid.traits = "shy,flirty";
  CHECK(persona_prompt(kid).find("flirty") == std::string::npos && persona_prompt(kid).find("shy") != std::string::npos);
  kid.age = "30";  // an adult age never overrides a description of a child
  CHECK(persona_prompt(kid).find("is a child") != std::string::npos);
  kid.desc = "A thirty year old baker.";
  CHECK(persona_prompt(kid).find("shy, flirty") != std::string::npos);
  Persona mum;
  mum.desc = "She is the mother to two little girls.", mum.age = "45";
  CHECK(persona_prompt(mum).find("is a child") == std::string::npos);
  mum.desc = "A little girl who plays mother to two dolls.";
  CHECK(persona_prompt(mum).find("is a child") != std::string::npos);
  mum.desc = "She is the mother to two little girls.", mum.age = "";
  CHECK(persona_prompt(mum).find("is a child") != std::string::npos);
  drop_persona(dir, 2);
  CHECK(load_persona(dir, 2).empty() && !std::filesystem::exists(persona_picture(dir, 2)));
  std::filesystem::remove_all(dir);
  CHECK(find_preset("Detective") == 5 && find_preset("patient tutor") == 1 && find_preset("nobody") < 0);
  CHECK(persona_request("Use the detective personality.") == "preset detective");
  CHECK(persona_request("set this chat's personality to a grumpy pirate") == "desc a grumpy pirate");
  CHECK(persona_request("Name your character Ivy.") == "name Ivy");
  CHECK(persona_request("Describe your character as a cheerful baker.") == "desc a cheerful baker.");
  CHECK(persona_request("set the character picture to /tmp/a.png") == "picture /tmp/a.png");
  CHECK(persona_request("Generate a character picture") == "generate");
  CHECK(persona_request("How are you today?").empty() && persona_request("Use the other door").empty());

  std::string t = "Look at this!\n\n[Picture: a misty lake at dawn]";
  std::string words = "qwen coder under 1.5 GB";
  CHECK(take_size_limit(words) == 1500000000 && words == "qwen coder");
  words = "tiny chat";
  CHECK(take_size_limit(words) == 0 && words == "tiny chat");
  CHECK(tag_speaker("Nick", "[Earlier in this scene: hair: wet]\nhi") == "[Earlier in this scene: hair: wet]\n[Nick] hi");
  std::vector<std::pair<bool, size_t>> talk;
  for (int i = 0; i < 30; i++) talk.push_back({i % 2 == 0, 100});
  CHECK(character_window(talk, 0) == 22 && character_window(talk, 22) == 22);
  talk.resize(8);
  talk[1].second = talk[3].second = talk[5].second = 2000;
  CHECK(character_window(talk, 0) == 4);
  CHECK(resolve_link("https://a.test/docs/x.html", "../b/y?q=1&amp;r=2#top") == "https://a.test/b/y?q=1&r=2");
  CHECK(resolve_link("https://a.test/docs/", "mailto:a@b.test").empty());
  CHECK(robots_allows("User-agent: *\nDisallow: /private\nAllow: /private/ok", "/private/x"));
  CHECK(robots_allows("User-agent: *\nDisallow: /private\nAllow: /private/ok", "/private/ok/1"));
  {
    std::string dir = (std::filesystem::temp_directory_path() / ("dan-scrape-" + random_hex(4))).string();
    WebFetch site = [](const std::string &url, size_t, WebPage &page) {
      page.url = url, page.type = "text/html";
      if (url == "https://a.test/docs/")
        page.body = "<html><head><title>Docs</title></head><body><h1>Docs</h1><p>Choose a story.</p>"
                    "<a href=\"two\">Two Boats</a> <a href='/elsewhere'>no</a> <a href=\"https://b.test/docs/\">no</a> "
                    "<a href=\"secret\">no</a> <a href=\"/about\">About</a></body></html>";
      else if (url == "https://a.test/docs/two")
        page.body = "<html><head><title>Two Boats</title><meta name=\"author\" content=\"Mina Cole\"></head><body>"
                    "<article><h1>Two Boats</h1><p>Two boats waited by the quiet harbor while the tide came in and the gulls called across the water.</p>"
                    "<p>The fishers checked their nets and told stories until the morning light reached the pier.</p></article></body></html>";
      else if (url == "https://a.test/about" || url == "https://a.test/docs/secret")
        page.body = "<html><head><title>About</title></head><body><p>This about page explains the site and should never be saved as a story.</p></body></html>";
      else if (url == "https://a.test/robots.txt") page.body = "User-agent: *\nDisallow: /docs/secret";
      else return false;
      return true;
    };
    Scrape got = scrape_site("https://a.test/docs/", 10, dir, site, nullptr, 0);
    CHECK(got.error.empty() && got.pages == 1 && got.data_files == 0);
    CHECK(std::filesystem::exists(dir + "/Two-Boats.txt"));
    CHECK(!std::filesystem::exists(dir + "/Docs.txt") && !std::filesystem::exists(dir + "/About.txt"));
    std::ifstream saved(dir + "/Two-Boats.txt");
    std::ostringstream text;
    text << saved.rdbuf();
    CHECK(text.str().find("Two boats waited by the quiet harbor") != std::string::npos && text.str().find('<') == std::string::npos);
    CHECK(text.str().find("by Mina Cole") == std::string::npos && text.str().find("Summary:") == std::string::npos);
    std::filesystem::remove_all(dir);
  }
  {
    std::string story = story_text(
        "<html><head><title>Night Sea</title><style>p{color:red}</style><script>var x='<p>no</p>'</script></head>"
        "<body><nav>Home Menu</nav><article><h1>Night Sea</h1><p>The sea is wide and the wind is cold tonight.</p>"
        "<p>She walked along the shore until the lamps went out.</p></article>"
        "<aside>Related stories</aside><footer>Copyright</footer></body></html>");
    CHECK(story.find("Night Sea") != std::string::npos);
    CHECK(story.find("The sea is wide and the wind is cold tonight.") != std::string::npos);
    CHECK(story.find("She walked along the shore") != std::string::npos);
    CHECK(story.find('<') == std::string::npos && story.find("Home Menu") == std::string::npos);
    CHECK(story.find("Related stories") == std::string::npos && story.find("Copyright") == std::string::npos);
    CHECK(story.find("color:red") == std::string::npos && story.find("var x") == std::string::npos);
  }
  {
    std::string dir = (std::filesystem::temp_directory_path() / ("dan-story-" + random_hex(4))).string();
    WebFetch site = [](const std::string &url, size_t, WebPage &page) {
      page.url = url, page.type = "text/html";
      if (url == "https://a.test/stories/")
        page.body = "<html><head><title>Stories</title></head><body><nav>Home</nav>"
                    "<h1>Stories</h1><p>Pick a story from this list of tales.</p>"
                    "<a href=\"night\">Night Sea</a> <a href=\"night?page=2\">Night Sea page 2</a> "
                    "<a href=\"/about\">About</a> <a href=\"/login\">Login</a></body></html>";
      else if (url == "https://a.test/stories/night")
        page.body = "<html><head><title>Night Sea</title><script>alert(1)</script></head><body>"
                    "<header>Site header</header><article><h1>Night Sea</h1>"
                    "<p>The sea is wide and the wind is cold tonight. She walked along the shore until the lamps went out, listening to the water.</p>"
                    "<a href=\"night?page=2\">Next page</a></article>"
                    "<footer>Copyright</footer></body></html>";
      else if (url == "https://a.test/stories/night?page=2")
        page.body = "<html><head><title>Night Sea</title></head><body><article><h1>Night Sea</h1>"
                    "<p>In the morning the boats came back with silver fish and the town woke to the smell of bread.</p>"
                    "</article></body></html>";
      else if (url == "https://a.test/about")
        page.body = "<html><head><title>About</title></head><body><p>About this story site and the people who keep it running for readers.</p></body></html>";
      else if (url == "https://a.test/login")
        page.body = "<html><head><title>Login</title></head><body><form><p>Please sign in to keep reading the stories on this site.</p></form></body></html>";
      else if (url == "https://a.test/robots.txt") page.body = "";
      else return false;
      return true;
    };
    Scrape got = scrape_site("https://a.test/stories/", 10, dir, site, nullptr, 0);
    CHECK(got.error.empty() && got.pages == 1);
    CHECK(std::filesystem::exists(dir + "/Night-Sea.txt"));
    CHECK(!std::filesystem::exists(dir + "/Stories.txt") && !std::filesystem::exists(dir + "/About.txt") &&
          !std::filesystem::exists(dir + "/Login.txt"));
    std::ifstream saved(dir + "/Night-Sea.txt");
    std::ostringstream text;
    text << saved.rdbuf();
    CHECK(text.str().find("Night Sea") != std::string::npos);
    CHECK(text.str().find("The sea is wide and the wind is cold tonight.") != std::string::npos);
    CHECK(text.str().find("In the morning the boats came back") != std::string::npos);
    CHECK(text.str().find('<') == std::string::npos && text.str().find("Site header") == std::string::npos);
    CHECK(text.str().find("Copyright") == std::string::npos && text.str().find("alert") == std::string::npos);
    CHECK(text.str().find("Pick a story") == std::string::npos);
    std::filesystem::remove_all(dir);
  }
  CHECK(story_filename("Night Sea!") == "Night-Sea.txt");
  {
    std::string dir = (std::filesystem::temp_directory_path() / ("dan-land-" + random_hex(4))).string();
    WebFetch site = [](const std::string &url, size_t, WebPage &page) {
      page.url = url, page.type = "text/html";
      if (url == "https://a.test/tales/")
        page.body = "<html><head><title>Tales</title></head><body><h1>Tales</h1><p>Choose a story.</p>"
                    "<a href=\"/tales/harbor\">Harbor Light</a> <a href=\"/tales/missing\">Missing Tale</a></body></html>";
      else if (url == "https://a.test/tales/harbor")
        page.body = "<html><head><title>Harbor Light</title><meta name=\"author\" content=\"Ada Quinn\"></head><body>"
                    "<h1>Harbor Light</h1><p>Summary: A keeper waits through one long night for a ship that never comes home.</p>"
                    "<p>Tags: sea, night. Rating: 4. Word count: 800.</p>"
                    "<ol><li><a href=\"/tales/harbor/1\">Chapter 1</a></li><li><a href=\"/tales/harbor/2\">Chapter 2</a></li></ol>"
                    "<a href=\"/tales/harbor/1\">Start reading</a></body></html>";
      else if (url == "https://a.test/tales/harbor/1")
        page.body = "<html><head><title>Harbor Light</title></head><body><article><h1>Chapter 1</h1>"
                    "<p>The lamp turned over the black water while Ada counted the boats that did not return.</p>"
                    "<a href=\"/tales/harbor/2\">Next chapter</a></article></body></html>";
      else if (url == "https://a.test/tales/harbor/2")
        page.body = "<html><head><title>Harbor Light</title></head><body><article><h1>Chapter 2</h1>"
                    "<p>At dawn the harbor was empty, and the keeper wrote the names of the missing ships in the log.</p>"
                    "</article></body></html>";
      else if (url == "https://a.test/tales/missing")
        page.body = "<html><head><title>Missing Tale</title></head><body><h1>Missing Tale</h1>"
                    "<p>Synopsis: This summary must never be saved as if it were the story itself.</p>"
                    "<p>Tags: lost. Word count: 10.</p><a href=\"/tales/missing/1\">Start reading</a></body></html>";
      else if (url == "https://a.test/robots.txt") page.body = "";
      else return false;
      return true;
    };
    Scrape got = scrape_site("https://a.test/tales/", 10, dir, site, nullptr, 0);
    CHECK(got.error.empty() && got.pages == 1 && got.skipped == 1);
    CHECK(std::filesystem::exists(dir + "/Harbor-Light.txt"));
    CHECK(!std::filesystem::exists(dir + "/Missing-Tale.txt") && !std::filesystem::exists(dir + "/Tales.txt"));
    std::ifstream saved(dir + "/Harbor-Light.txt");
    std::ostringstream text;
    text << saved.rdbuf();
    CHECK(text.str().find("The lamp turned over the black water") != std::string::npos);
    CHECK(text.str().find("At dawn the harbor was empty") != std::string::npos);
    CHECK(text.str().find("by Ada Quinn") == std::string::npos && text.str().find("Summary:") == std::string::npos);
    CHECK(text.str().find("A keeper waits through one long night") == std::string::npos);
    std::filesystem::remove_all(dir);
  }
  {
    std::string dir = (std::filesystem::temp_directory_path() / ("dan-full-" + random_hex(4))).string();
    WebFetch site = [](const std::string &url, size_t, WebPage &page) {
      page.url = url, page.type = "text/html";
      if (url == "https://a.test/works/hill")
        page.body = "<html><head><title>Green Hill</title><meta name=\"author\" content=\"Jon Hale\"></head><body>"
                    "<h1>Green Hill</h1><p>Blurb: Two friends climb a hill and argue about the weather.</p>"
                    "<p>Tags: hill. Word count: 400.</p><a href=\"/works/hill/full\">Entire work</a>"
                    "<a href=\"/works/hill/1\">Chapter 1</a></body></html>";
      else if (url == "https://a.test/works/hill/full")
        page.body = "<html><head><title>Green Hill</title></head><body><article>"
                    "<p>They climbed until the town was small, and the wind took their argument apart.</p>"
                    "<p>On the way down they agreed that the hill had been worth the cold morning.</p>"
                    "</article></body></html>";
      else if (url == "https://a.test/works/hill/1")
        page.body = "<html><head><title>Green Hill</title></head><body><p>This chapter should not be used when the entire work is offered.</p></body></html>";
      else if (url == "https://a.test/robots.txt") page.body = "";
      else return false;
      return true;
    };
    Scrape got = scrape_site("https://a.test/works/hill", 10, dir, site, nullptr, 0);
    CHECK(got.error.empty() && got.pages == 1 && got.skipped == 0);
    std::ifstream saved(dir + "/Green-Hill.txt");
    std::ostringstream text;
    text << saved.rdbuf();
    CHECK(text.str().find("by Jon Hale") == std::string::npos && text.str().find("Summary:") == std::string::npos);
    CHECK(text.str().find("They climbed until the town was small") != std::string::npos);
    CHECK(text.str().find("This chapter should not be used") == std::string::npos);
    std::filesystem::remove_all(dir);
  }
  {
    std::string dir = (std::filesystem::temp_directory_path() / ("dan-skip-" + random_hex(4))).string();
    WebFetch site = [](const std::string &url, size_t, WebPage &page) {
      page.url = url, page.type = "text/html";
      if (url == "https://a.test/only/summary")
        page.body = "<html><head><title>Closed Tale</title></head><body><h1>Closed Tale</h1>"
                    "<p>Description: A locked story whose chapters cannot be opened from this page.</p>"
                    "<p>Tags: locked. Rating: 3.</p><a href=\"/only/summary/1\">Start reading</a></body></html>";
      else if (url == "https://a.test/robots.txt") page.body = "";
      else return false;
      return true;
    };
    Scrape got = scrape_site("https://a.test/only/summary", 10, dir, site, nullptr, 0);
    CHECK(!std::filesystem::exists(dir));
    CHECK(!got.error.empty() && got.pages == 0 && got.skipped == 1);
    CHECK(!std::filesystem::exists(dir + "/Closed-Tale.txt"));
    std::filesystem::remove_all(dir);
  }
  {
    std::string dir = (std::filesystem::temp_directory_path() / ("dan-ao3-" + random_hex(4))).string();
    int full_fetches = 0, adult_fetches = 0;
    WebFetch site = [&](const std::string &url, size_t, WebPage &page) {
      page.url = url, page.type = "text/html";
      if (url == "https://archiveofourown.org/robots.txt") page.body = "User-agent: *\nDisallow: /downloads/";
      else if (url == "https://archiveofourown.org/works/55")
        page.body = "<html><body><p>This work could have adult content. If you proceed you have agreed that you are willing to see such content.</p>"
                    "<a href=\"/works/55?view_adult=true\">Yes, Continue</a></body></html>";
      else if (url.find("view_full_work=true") != std::string::npos) {
        full_fetches++;
        adult_fetches += url.find("view_adult=true") != std::string::npos;
        page.body =
            "<html><head><title>Night Ferry - Chapter 1 - Mina Cole - Fandom | Archive of Our Own</title></head><body>"
            "<div id=\"main\" role=\"main\"><dl class=\"work meta group\"><dt>Rating:</dt><dd>General Audiences</dd>"
            "<dt>Words:</dt><dd>900</dd></dl><div class=\"preface group\"><h2 class=\"title heading\">Night Ferry</h2>"
            "<h3 class=\"byline heading\">Mina Cole</h3><div class=\"summary module\"><h3 class=\"heading\">Summary:</h3>"
            "<blockquote class=\"userstuff\"><p>A short summary that must not be saved as the story.</p></blockquote></div>"
            "<div class=\"notes module\"><h3 class=\"heading\">Notes:</h3><div class=\"userstuff\"><p>Author notes that must not be saved.</p></div></div></div>"
            "<div id=\"chapters\"><div class=\"chapter\"><div class=\"chapter preface group\"><h3 class=\"title\">Chapter 1</h3>"
            "<div class=\"summary module\"><p>Chapter summary must not be saved.</p></div></div>"
            "<div class=\"userstuff module\" role=\"article\"><p>The ferry left the dock after midnight, and the river kept the town's lights behind it.</p></div></div>"
            "<div class=\"chapter\"><div class=\"userstuff module\" role=\"article\">"
            "<p>By morning the ferry had crossed, and the passengers stepped onto the far shore.</p></div></div></div>"
            "<div id=\"feedback\"><div class=\"notes module\"><p>End notes must not be saved.</p></div></div>"
            "<div id=\"kudos\"><p>Kudos must not be saved.</p></div><div id=\"comments\"><p>A comment must not be saved.</p></div>"
            "</div></body></html>";
      } else return false;
      return true;
    };
    Scrape got = scrape_site("https://archiveofourown.org/works/55", 5, dir, site, nullptr, 0);
    CHECK(got.error.empty() && got.pages == 1 && full_fetches == 1 && adult_fetches == 1);
    CHECK(std::filesystem::exists(dir + "/Night-Ferry.txt"));
    std::ifstream saved(dir + "/Night-Ferry.txt");
    std::ostringstream text;
    text << saved.rdbuf();
    CHECK(text.str().find("The ferry left the dock after midnight") != std::string::npos);
    CHECK(text.str().find("By morning the ferry had crossed") != std::string::npos);
    CHECK(text.str().find("short summary") == std::string::npos && text.str().find("Author notes") == std::string::npos);
    CHECK(text.str().find("Chapter summary") == std::string::npos && text.str().find("End notes") == std::string::npos);
    CHECK(text.str().find("Kudos") == std::string::npos && text.str().find("comment") == std::string::npos);
    CHECK(text.str().find("Mina Cole") == std::string::npos && text.str().find("Summary:") == std::string::npos);
    CHECK(text.str().find("General Audiences") == std::string::npos && text.str().find("Night Ferry") == std::string::npos);
    std::filesystem::remove_all(dir);
  }
  CHECK(story_key("https://archiveofourown.org/works/55") == "ao3:55");
  CHECK(story_key("https://archiveofourown.org/works/55/chapters/9") == "ao3:55");
  CHECK(story_key("https://archiveofourown.org/works/55?view_adult=true&view_full_work=true") == "ao3:55");
  CHECK(story_key("https://archiveofourown.org/works/55/chapters/9?view_full_work=true#comments") == "ao3:55");
  CHECK(story_key("https://ArchiveOfOurOwn.org/works/55/") == "ao3:55");
  {
    std::string dir = (std::filesystem::temp_directory_path() / ("dan-unlim-" + random_hex(4))).string();
    std::atomic<bool> cancel{false};
    std::atomic<int> saved{0};
    WebFetch site = [&](const std::string &url, size_t, WebPage &page) {
      page.url = url, page.type = "text/html";
      if (url == "https://a.test/many/") {
        page.body = "<html><head><title>Many</title></head><body><h1>Many</h1><p>Choose a story.</p>";
        for (int i = 1; i <= 6; i++) page.body += "<a href=\"/many/" + std::to_string(i) + "\">Tale " + std::to_string(i) + "</a> ";
        page.body += "</body></html>";
      } else if (url.rfind("https://a.test/many/", 0) == 0 && url.size() > 20) {
        std::string n = url.substr(20);
        page.body = "<html><head><title>Tale " + n + "</title></head><body><article><h1>Tale " + n +
                    "</h1><p>This is the full text of made up tale number " + n +
                    " and it is long enough to be saved as a story of its own for the scrape.</p></article></body></html>";
        if (saved.load() >= 2) cancel = true;
      } else if (url == "https://a.test/robots.txt") page.body = "";
      else return false;
      return true;
    };
    Scrape got = scrape_site("https://a.test/many/", 0, dir, site, &cancel, 0, &saved);
    CHECK(got.stopped && got.error.empty() && got.pages >= 1 && got.pages < 6);
    CHECK(std::filesystem::exists(dir + "/Tale-1.txt") || std::filesystem::exists(dir + "/Tale-2.txt"));
    int files = 0;
    for (auto &e : std::filesystem::directory_iterator(dir))
      if (e.path().extension() == ".txt") files++;
    CHECK(files == got.pages);
    std::filesystem::remove_all(dir);
  }
  {
    std::string dir = (std::filesystem::temp_directory_path() / ("dan-dedupe-" + random_hex(4))).string();
    int story_fetches = 0;
    WebFetch site = [&](const std::string &url, size_t, WebPage &page) {
      page.url = url, page.type = "text/html";
      if (url == "https://a.test/once/")
        page.body = "<html><head><title>Once</title></head><body><h1>Once</h1><p>Choose a story.</p>"
                    "<a href=\"/once/river\">River Tale</a></body></html>";
      else if (url == "https://a.test/once/river") {
        story_fetches++;
        page.body = "<html><head><title>River Tale</title></head><body><article><h1>River Tale</h1>"
                    "<p>The river kept moving after midnight and the town stayed quiet along the bank until morning came.</p>"
                    "</article></body></html>";
      } else if (url == "https://a.test/robots.txt") page.body = "";
      else return false;
      return true;
    };
    Scrape first = scrape_site("https://a.test/once/", 10, dir, site, nullptr, 0);
    CHECK(first.error.empty() && first.pages == 1 && story_fetches == 1);
    CHECK(std::filesystem::exists(dir + "/" + kScrapeIndex));
    int after_first = story_fetches;
    std::atomic<int> dups{0};
    Scrape second = scrape_site("https://a.test/once/", 10, dir, site, nullptr, 0, nullptr, nullptr, &dups);
    CHECK(second.error.empty() && second.pages == 0 && second.duplicates >= 1 && dups.load() >= 1);
    CHECK(story_fetches == after_first);
    Dataset trained = read_dataset(dir);
    CHECK(trained.error.empty() && trained.samples.size() >= 1);
    for (auto &s : trained.samples) CHECK(s.answer.find("DAN scrape index") == std::string::npos);
    std::filesystem::remove_all(dir);
  }
  {
    std::string dir = (std::filesystem::temp_directory_path() / ("dan-old-" + random_hex(4))).string();
    int story_fetches = 0;
    WebFetch site = [&](const std::string &url, size_t, WebPage &page) {
      page.url = url, page.type = "text/html";
      if (url == "https://a.test/old/")
        page.body = "<html><head><title>Old</title></head><body><h1>Old</h1><p>Choose a story.</p>"
                    "<a href=\"/old/river\">River Tale</a></body></html>";
      else if (url == "https://a.test/old/river") {
        story_fetches++;
        page.body = "<html><head><title>River Tale</title></head><body><article><h1>River Tale</h1>"
                    "<p>The river kept moving after midnight and the town stayed quiet along the bank until morning came.</p>"
                    "</article></body></html>";
      } else if (url == "https://a.test/robots.txt") page.body = "";
      else return false;
      return true;
    };
    Scrape first = scrape_site("https://a.test/old/", 10, dir, site, nullptr, 0);
    CHECK(first.error.empty() && first.pages == 1);
    std::filesystem::remove(dir + "/" + kScrapeIndex);
    int after_first = story_fetches;
    Scrape rebuilt = scrape_site("https://a.test/old/", 10, dir, site, nullptr, 0);
    CHECK(rebuilt.error.empty() && rebuilt.pages == 0 && rebuilt.duplicates >= 1);
    CHECK(story_fetches == after_first + 1);
    Scrape again = scrape_site("https://a.test/old/", 10, dir, site, nullptr, 0);
    CHECK(again.error.empty() && again.pages == 0 && again.duplicates >= 1);
    CHECK(story_fetches == after_first + 1);
    std::filesystem::remove_all(dir);
  }
  {
    std::string dir = (std::filesystem::temp_directory_path() / ("dan-429-" + random_hex(4))).string();
    int tries = 0;
    WebFetch site = [&](const std::string &url, size_t, WebPage &page) {
      page.url = url, page.type = "text/html";
      if (url == "https://a.test/retry/story") {
        tries++;
        if (tries == 1) {
          page.status = 429, page.retry_after = 0;
          return false;
        }
        page.status = 200;
        page.body = "<html><head><title>Retry Tale</title></head><body><article><h1>Retry Tale</h1>"
                    "<p>The archive asked the scraper to wait and then handed over the rest of the made up story text.</p>"
                    "</article></body></html>";
        return true;
      }
      if (url == "https://a.test/robots.txt") page.body = "";
      else return false;
      return true;
    };
    Scrape got = scrape_site("https://a.test/retry/story", 5, dir, site, nullptr, 0);
    CHECK(got.error.empty() && got.pages == 1 && tries >= 2);
    CHECK(std::filesystem::exists(dir + "/Retry-Tale.txt"));
    std::filesystem::remove_all(dir);
  }
  {
    std::string a = (std::filesystem::temp_directory_path() / ("dan-known-a-" + random_hex(4))).string();
    std::string b = (std::filesystem::temp_directory_path() / ("dan-known-b-" + random_hex(4))).string();
    int story_fetches = 0;
    WebFetch site = [&](const std::string &url, size_t, WebPage &page) {
      page.url = url, page.type = "text/html";
      if (url == "https://archiveofourown.org/works/77") {
        story_fetches++;
        page.body = "<html><head><title>Known Work - Archive of Our Own</title></head><body>"
                    "<div id=\"chapters\"><div class=\"userstuff\"><p>This made up work is saved once and then skipped on the next run from another folder.</p>"
                    "<p>The second paragraph keeps the story long enough to count as readable text for the scraper.</p></div></div>"
                    "</body></html>";
      } else if (url.find("view_full_work=true") != std::string::npos) {
        story_fetches++;
        page.url = url;
        page.body = "<html><head><title>Known Work - Archive of Our Own</title></head><body>"
                    "<div id=\"chapters\"><div class=\"userstuff\"><p>This made up work is saved once and then skipped on the next run from another folder.</p>"
                    "<p>The second paragraph keeps the story long enough to count as readable text for the scraper.</p></div></div>"
                    "</body></html>";
      } else if (url == "https://archiveofourown.org/robots.txt") page.body = "";
      else return false;
      return true;
    };
    Scrape first = scrape_site("https://archiveofourown.org/works/77", 5, a, site, nullptr, 0);
    CHECK(first.error.empty() && first.pages == 1);
    StoryIndex known;
    load_story_indexes({a}, known);
    int after = story_fetches;
    Scrape second = scrape_site("https://archiveofourown.org/works/77/chapters/3?view_adult=true", 5, b, site, nullptr, 0, nullptr, &known);
    CHECK(second.error.empty() && second.pages == 0 && second.duplicates >= 1);
    CHECK(story_fetches == after);
    std::filesystem::remove_all(a);
    std::filesystem::remove_all(b);
  }
  {
    std::string dir = (std::filesystem::temp_directory_path() / ("dan-pref-" + random_hex(4))).string();
    WebFetch site = [](const std::string &url, size_t, WebPage &page) {
      page.url = url, page.type = "text/html";
      if (url == "https://a.test/works/only")
        page.body = "<html><head><title>Only Preface</title></head><body><div role=\"main\">"
                    "<div class=\"preface group\"><h2 class=\"title heading\">Only Preface</h2>"
                    "<div class=\"summary module\"><p>This preface is long enough to look like a story if the extractor stops too soon, but it is not the story.</p></div>"
                    "</div><div id=\"chapters\"></div></div></body></html>";
      else if (url == "https://a.test/robots.txt") page.body = "";
      else return false;
      return true;
    };
    Scrape got = scrape_site("https://a.test/works/only", 5, dir, site, nullptr, 0);
    CHECK(got.pages == 0 && !std::filesystem::exists(dir + "/Only-Preface.txt"));
    std::filesystem::remove_all(dir);
  }
  // EPUB links: typed ones are downloaded, a page's own obey robots.txt, and its text is not kept.
  {
    std::map<std::string, std::pair<std::string, std::string>> site = {
        {"https://a.com/robots.txt", {"text/plain", "User-agent: *\nDisallow: /private"}},
        {"https://a.com/private/x.epub", {"application/epub+zip", std::string("PK\x03\x04x", 5)}},
        {"https://a.com/books", {"text/html", "<a href='/one.epub.images'>1</a><a href='/private/y.epub'>2</a><a href='/about'>3</a>"}},
        {"https://a.com/one.epub.images", {"application/epub+zip", std::string("PK\x03\x04y", 5)}}};
    int fetched_about = 0;
    WebFetch fake = [&](const std::string &url, size_t, WebPage &page) {
      fetched_about += url == "https://a.com/about" || url == "https://a.com/private/y.epub";
      auto it = site.find(url);
      if (it == site.end()) return false;
      page.url = url, page.type = it->second.first, page.body = it->second.second;
      return true;
    };
    std::string dir = (std::filesystem::temp_directory_path() / ("dan-epub-" + random_hex(4))).string();
    Scrape got = scrape_epubs({"https://a.com/private/x.epub", "https://a.com/books"}, 10, dir, fake, nullptr, 0);
    CHECK(got.error.empty() && got.data_files == 2 && fetched_about == 0);
    CHECK(std::filesystem::exists(dir + "/book-2.epub") && std::filesystem::file_size(dir + "/book-2.epub") == 5);
    std::filesystem::remove_all(dir);
  }

  std::string r = "Luna: \xE2\x80\x9CLuna,\xE2\x80\x9D *Luna softly says* \"Take it.\" *Luna's eyes shine*";
  strip_speakers(r, "Luna", "Nick");
  CHECK(r == "*I softly say* \"Take it.\" *My eyes shine*");
  r = "Luna: \"Hi.\"\nTom: *Luna smiles at me* \"Hey.\"\n[Who replies, in this order: Luna, then Tom. Start each one's part on a new line with their name in brackets, like [Luna]. Nobody else speaks.]";
  strip_speakers(r, "Luna", "Nick");
  CHECK(r == "Luna: \"Hi.\"\nTom: *Luna smiles at me* \"Hey.\"");
  std::vector<CastMember> cast = cast_list("Mom, Tom the bartender, my aunt");
  CHECK(cast.size() == 3 && cast[1].name == "Tom" && cast[1].desc == "the bartender" && cast[2].name == "Aunt");
  CHECK(cast_list(join_cast(cast)).size() == 3 && cast_list("Mia: kind, loud\n").size() == 1);
  std::string who;
  CHECK(speaker_label("[Mom] Hey", 0, {}, who) && who == "Mom");
  CHECK(speaker_label("**tom:** Yo", 0, {"Tom"}, who) && who == "Tom");
  CHECK(!speaker_label("Look: the sun", 0, {"Tom"}, who));
  auto order = responders("\"Thanks, Tom. Did Mom call?\"", "Ivy", cast, "", 1);
  CHECK(order.size() == 2 && order[0] == "Tom" && order[1] == "Mom");
  CHECK(responders("Mom said she is tired", "Ivy", cast, "Ivy", 1) == std::vector<std::string>{"Ivy"});
  CHECK(responders("how are you all?", "Ivy", cast, "", 1).size() == 4);
  r = "[Ivy]: Hello!\n[Nick] Hi back";
  strip_speakers(r, "Ivy", "Nick");
  CHECK(r == "Hello!");
  r = "[Iv";
  strip_speakers(r, "Ivy", "Nick", true);
  CHECK(r.empty());
  r = "*I lean forward,* \"Hm.\" *I lean forward eagerly I lean forward confidently*";
  strip_speakers(r, "Ivy", "Nick");
  CHECK(r == "*I lean forward,* \"Hm.\"");
  r = "*I smile and wave, then I smile and nod*";
  strip_speakers(r, "Ivy", "Nick");
  CHECK(r == "*I smile and wave, then*");
  r = "[Nick] *I wave*\nNick: my turn";
  strip_speakers(r, "Ivy", "Nick");
  CHECK(r == "*I wave*");
  std::vector<CastMember> aunts = cast_list("Aunt Lisa: tall\nAunt May: short\tfemale\t40\tshy\n");
  CHECK(aunts[1].age == "40" && cast_list(join_cast(aunts))[1].traits == "shy");
  CHECK(responders("hey Aunt", "Ivy", aunts, "", 1).size() == 2);
  CHECK(responders("hey Aunt May", "Ivy", aunts, "", 1) == std::vector<std::string>{"Aunt May"});
  CHECK(responders("Lisa, come here", "Ivy", aunts, "", 1) == std::vector<std::string>{"Aunt Lisa"});
  r = "Tom: \"Hey.\"\n**Nick**: I wave back";
  strip_speakers(r, "Ivy", "Nick");
  CHECK(r == "Tom: \"Hey.\"");
  CHECK(mark_emphasis("/i softly, I /b mean it.") == "*softly*, I **mean** it.");
  CHECK(mark_emphasis("/run dir /b") == "/run dir /b");
  CHECK(quote_speech("fuck you *with confusion*") == "\"fuck you\" *with confusion*");
  CHECK(quote_speech("I **really** mean it. *shrugs*") == "\"I **really** mean it.\" *shrugs*");
  CHECK(quote_speech("[Earlier in this scene: hair: wet]\nshe said \"no\"") == "[Earlier in this scene: hair: wet]\nshe said \"no\"");
  auto marks = emphasis("*a **b** c* 2*3*4");
  CHECK(marks[1] == kItalicText && marks[5] == (kItalicText | kBoldText) && (marks[3] & kMarker) && !marks[14]);
  CHECK(take_scene_tag(t) == "a misty lake at dawn" && t == "Look at this!");
  t = "*[image: <lora:x:1> red barn]* Nice.";
  CHECK(take_scene_tag(t) == "lora:x:1 red barn" && t == "Nice.");
  t = "Hi <picture>old stone bridge</picture>";
  CHECK(take_scene_tag(t) == "old stone bridge" && t == "Hi");
  t = "Hi\n[Pict";
  CHECK(take_scene_tag(t, true).empty() && t == "Hi");
  t = "See [1] and [note: x]";
  CHECK(take_scene_tag(t).empty() && t == "See [1] and [note: x]");
  t = "[Picture: short visual description of what the picture shows]";
  CHECK(take_scene_tag(t).empty() && t.empty());
  std::string told = "We climb the last ridge and the whole valley opens below us, with a silver river winding past the old castle walls.";
  CHECK(fits_scene("a silver river below an old castle", "Look!", told));
  CHECK(!fits_scene("numbers on a whiteboard", "add 1 and 2", "That is 3.") && !fits_scene("coffee on a park bench", "Hi", told));
  std::string what;
  CHECK(scene_file(scene_record("2026-ab.png", "a red barn"), &what) == "2026-ab.png" && what == "a red barn");
  CHECK(scene_file("[chat picture] ../x.png a barn").empty() && scene_file("Done.").empty());
  CHECK(!unsafe_scene("children playing in a park", "Sam", "We went to the park."));
  CHECK(!unsafe_scene("a misty lake at dawn", "Old Bram", "Tell me a story."));
  CHECK(unsafe_scene("a naked teenager", "", ""));
  CHECK(unsafe_scene("nude figure on a bed", "She is 15 years old.", ""));
  CHECK(unsafe_scene("nude figure on a bed", "a fifteen-year-old", ""));
  CHECK(unsafe_scene("a portrait in a bedroom", "Ivy", "I'm 14 and this is sexy"));
  CHECK(unsafe_scene("nude figure on a bed", "Ivy", "", "back in middle school"));
  CHECK(unsafe_scene("loli portrait", "", ""));
  CHECK(!unsafe_scene("a sexy adult woman in a red dress", "Ivy, 30 years old", "Hello."));
}

static void test_custom() {
  Dataset d = parse_dataset(R"({"instruction":"Translate","input":"hello","output":"hola"})" "\n" R"({"instruction":"Greet","input":"","output":"hi"})", "jsonl");
  CHECK(d.format == "JSON Lines with instruction/output pairs" && d.samples.size() == 2 && d.samples[0].prompt == "Translate\n\nhello");
  d = parse_dataset(R"([{"messages":[{"role":"system","content":"Be nice"},{"role":"user","content":"Hi"},{"role":"assistant","content":"Hello"}]}])", "json");
  CHECK(d.format == "JSON with chat conversations" && d.samples[0].system == "Be nice" && d.samples[0].answer == "Hello");
  d = parse_dataset(R"({"data":[{"conversations":[{"from":"human","value":"2+2?"},{"from":"gpt","value":"4"}]}]})");
  CHECK(d.samples.size() == 1 && d.samples[0].answer == "4");
  d = parse_dataset("question,answer\n\"Why, though?\",\"Because \"\"reasons\"\"\"\nHow?,Easily\n", "csv");
  CHECK(d.format == "CSV with question/answer pairs" && d.samples[0].prompt == "Why, though?" && d.samples[0].answer == "Because \"reasons\"");
  d = parse_dataset("Q: What is up?\nA: The sky.\nQ: Why?\nA: Gravity.\n", "txt");
  CHECK(d.format == "Text with question/answer pairs" && d.samples.size() == 2);
  d = parse_dataset("Once upon a time there was a fox.\n\nIt lived in the woods.", "txt");
  CHECK(d.format == "Plain text" && d.samples.size() == 1 && d.samples[0].prompt.empty());
  CHECK(!parse_dataset("  ").error.empty());
  CHECK(autocorrect("i know .  its  best") == "I know. Its best");
  CHECK(autocorrect("see e.g. main.cpp, or my iPhone. ok") == "See e.g. main.cpp, or my iPhone. Ok");
  CHECK(autocorrect("a wrapped\nline :)\n\nnew one") == "A wrapped\nline :)\n\nNew one");
  CHECK(autocorrect("for (i=0;;) { i++; }") == "for (i=0;;) { i++; }");
  Spelling sp = {{"dont", {"font", "don't"}}, {"Teh", {"Eh", "The"}}, {"alot", {"a lot", "alto"}}, {"zzqqx", {}},
                 {"Jamal", {"Jamaal"}}, {"definately", {"definitely"}}, {"qrs", {"completely different"}}};
  CHECK(autocorrect("Teh cat. Jamal i dont alot", sp) == "The cat. Jamal I don't a lot");
  CHECK(autocorrect("zzqqx definately qrs", sp) == "Zzqqx definitely qrs");
  CHECK(custom_name("My Chef Bot!") == "my-chef-bot");
  {
    std::ofstream("page.html") << "<html><head><title>Site</title></head><body><nav>Home Menu</nav>"
                                  "<p>The sea is wide and the wind is cold tonight.</p><footer>Copyright</footer></body></html>";
    Dataset d = read_dataset("page.html");
    std::string all;
    for (auto &s : d.samples) all += s.answer;
    CHECK(all.find("The sea is wide") != std::string::npos);
    CHECK(all.find("Menu") == std::string::npos && all.find("Copyright") == std::string::npos && all.find("Site") == std::string::npos);
    std::remove("page.html");
  }
  std::string local;
  CHECK(dataset_link("https://huggingface.co/datasets/a/b/blob/main/data/x.jsonl?download=true", local) ==
            "https://huggingface.co/datasets/a/b/resolve/main/data/x.jsonl" && local == "a-b-resolve-main-data-x.jsonl");
  CHECK(dataset_link("https://huggingface.co/datasets/a/b/resolve/main/x.parquet", local).empty());
  CHECK(dataset_link("https://huggingface.co/datasets/a/b", local).empty());
  CHECK(dataset_link("https://example.com/x.jsonl", local).empty());
  CHECK(dataset_repo("https://huggingface.co/datasets/a/b") == "a/b" && dataset_repo("a/b") == "a/b");
  CHECK(dataset_repo("/home/x.csv").empty() && dataset_repo("https://example.com/a/b").empty());
  CHECK(training_gguf({{"mmproj-f16.gguf", 1}, {"m-Q4_K_M.gguf", 2}, {"m-Q8_0.gguf", 4}, {"m-f16.gguf", 8}}) == "m-Q8_0.gguf");
  CHECK(training_gguf({{"m-00001-of-00002.gguf", 9}}).empty());
  CHECK(data_file({{"README.md", 1}, {"data/test.jsonl", 2}, {"data/train.jsonl", 3}, {"notes.txt", 1}}) == "data/train.jsonl");
  CHECK(data_file({{"README.md", 1}, {"data/train.parquet", 2}}).empty());
  CHECK(custom_request("Create a custom AI called Chef using Qwen3 0.6B.") == "new chef Qwen3 0.6B");
  CHECK(custom_request("create a custom ai") == "new ");
  CHECK(custom_request("add the dataset ~/food.jsonl to chef") == "data chef ~/food.jsonl");
  CHECK(custom_request("add the dataset /tmp/a.csv") == "data . /tmp/a.csv");
  CHECK(custom_request("train my custom AI chef") == "train chef");
  CHECK(custom_request("list my custom AIs") == "list");
  CHECK(custom_request("add the dataset to the report").empty());
  std::string dir = "/tmp/dan-custom-" + std::to_string(getpid());
  CustomAIs cs{dir};
  CustomAI c, g;
  c.name = "chef", c.base = "/b.gguf", c.samples = 1;
  cs.save(c);
  CHECK(cs.add("chef", {{"", "q", "a"}}) && load_samples(cs.path("chef") + "/dataset.jsonl").size() == 1);
  CHECK(cs.get("chef", g) && g.base == "/b.gguf" && cs.list().size() == 1 && !cs.get("../x", g));
  CHECK(cs.rate("chef", {"", "hi", "hello"}, true) == 2 && cs.rate("chef", {"", "hi", "hello"}, true) == 2);
  CHECK(cs.rate("chef", {"", "hi", "hello"}, false) == 1);
  std::filesystem::remove_all(dir);
}

static void test_datasets() {
  std::string root = "/tmp/dan-datasets-" + std::to_string(getpid());
  std::filesystem::remove_all(root);
  std::filesystem::create_directories(root + "/datasets/web-aaa111");
  std::filesystem::create_directories(root + "/datasets/epub-bbb222");
  std::ofstream(root + "/datasets/web-aaa111/story.txt") << "Once upon a time a fox crossed the river.\n";
  std::ofstream(root + "/datasets/epub-bbb222/book.txt") << "Chapter one. The ship left at dawn.\n";
  std::ofstream(root + "/outside.jsonl") << "{\"prompt\":\"Hi\",\"answer\":\"Hello\"}\n";

  CustomAIs cs{root + "/custom"};
  CustomAI chef, baker;
  chef.name = "chef", chef.base = "/b.gguf", chef.sources = "web-aaa111", chef.samples = 1;
  baker.name = "baker", baker.base = "/b.gguf", baker.sources = "epub-bbb222", baker.samples = 1;
  cs.save(chef);
  cs.save(baker);
  CHECK(cs.add("chef", {{"", "", "fox"}}));
  CHECK(cs.add("baker", {{"", "", "ship"}}));

  Datasets ds;
  ds.dir = root + "/datasets";
  ds.customs = &cs;
  ds.note(root + "/datasets/web-aaa111", "chef");
  ds.note(root + "/datasets/epub-bbb222", "baker");
  ds.note(root + "/outside.jsonl", "chef");

  auto all = ds.list();
  CHECK(all.size() >= 4);
  DatasetInfo web, epub, formatted, outside;
  CHECK(ds.find("web-aaa111", web) && web.used_by.size() == 1 && web.used_by[0] == "chef" && web.items == 1 && web.bytes > 0);
  CHECK(ds.find("epub-bbb222", epub) && epub.used_by[0] == "baker");
  CHECK(ds.find("formatted-chef", formatted) && formatted.formatted && formatted.used_by[0] == "chef" && formatted.items == 1);
  CHECK(ds.find("1", web));
  CHECK(ds.find("outside.jsonl", outside) && !outside.owned);

  CHECK(ds.rename("web-aaa111", "Cooking Stories").empty());
  CHECK(ds.find("cooking-stories", web) && web.name == "cooking-stories");
  CHECK(std::filesystem::exists(root + "/datasets/cooking-stories/story.txt"));
  CHECK(!std::filesystem::exists(root + "/datasets/web-aaa111"));
  CustomAI got;
  CHECK(cs.get("chef", got) && got.sources.find("cooking-stories") != std::string::npos);
  CHECK(got.sources.find("web-aaa111") == std::string::npos);

  std::string kept = ds.keep_formatted("chef");
  CHECK(!kept.empty() && std::filesystem::exists(kept + "/dataset.jsonl"));
  CHECK(cs.remove("chef"));
  ds.forget_ai("chef");
  CHECK(ds.find("cooking-stories", web) && web.unused());
  CHECK(ds.find("chef-formatted", formatted) && formatted.unused() && formatted.formatted);
  CHECK(ds.find("epub-bbb222", epub) && !epub.unused() && epub.used_by[0] == "baker");

  CHECK(ds.remove("cooking-stories").empty());
  CHECK(!std::filesystem::exists(root + "/datasets/cooking-stories"));
  CHECK(ds.remove("outside.jsonl").empty());
  CHECK(std::filesystem::exists(root + "/outside.jsonl"));
  CHECK(!ds.find("cooking-stories", web));

  ds.keep_formatted("baker");
  CHECK(cs.remove("baker"));
  CHECK(ds.remove_owned_for("baker").empty());
  ds.forget_ai("baker");
  CHECK(!std::filesystem::exists(root + "/datasets/epub-bbb222"));
  CHECK(ds.find("chef-formatted", formatted) && formatted.unused());

  std::filesystem::remove_all(root);
  std::filesystem::remove(root + "/outside.jsonl");
}

static void test_mediagen() {
  CHECK(video_request("Generate a video of a fox running.") == "a fox running");
  CHECK(video_request("what is a video").empty());
  GenProgress p;
  std::string pend;
  read_progress("[I] sampling started: method=euler, steps=4\n\r  |====>   | 1/4 -   6.33s/it - ETA 00:19\r  |==", pend, p);
  CHECK(p.phase == 1 && p.step == 1 && p.steps == 4 && p.sample_ms == 6330);
  read_progress("==| 2/4 -   2.00it/s\r[I] sample completed in 3 s\n", pend, p);
  CHECK(p.phase == 2 && p.step == 2 && p.sample_ms == 500);
  CHECK(video_parts("/nonexistent", "wan.gguf").size() == 2);
  for (auto &c : video_ladder()) CHECK(video_problem(url_model_name(c.url)).empty());
  CHECK(video_family("FastWan2.2-TI2V-5B-q6_k.gguf") == "wan5b");
  CHECK(video_family("ltx-2.5-22b-distilled-Q4_K_M.gguf") == "ltx");
  CHECK(video_family("hunyuanvideo1.5_480p_t2v-Q4_K_M.gguf") == "hunyuan");
  CHECK(video_problem("kandinsky6_lite.gguf").find("Kandinsky") != std::string::npos);
  CHECK(!video_problem("Wan2.2-T2V-A14B-HighNoise-Q4_K_M.gguf").empty());
  CHECK(!video_problem("Wan2.2-I2V-A14B-LowNoise-Q4_K_M.gguf").empty());
  CHECK(video_pair("LowNoise/Wan2.2-T2V-A14B-LowNoise-Q4_K_M.gguf") == "HighNoise/Wan2.2-T2V-A14B-HighNoise-Q4_K_M.gguf");
  CHECK(video_pair("wan2.2_t2v_low_noise_14B_Q4_K_M.gguf") == "wan2.2_t2v_high_noise_14B_Q4_K_M.gguf");
  auto a14 = video_parts("/nonexistent", "Wan2.2-T2V-A14B-LowNoise-Q4_K_M.gguf", "https://x/LowNoise/Wan2.2-T2V-A14B-LowNoise-Q4_K_M.gguf");
  CHECK(a14.size() == 5 && a14[0].first == "https://x/HighNoise/Wan2.2-T2V-A14B-HighNoise-Q4_K_M.gguf");
  CHECK(video_parts("/nonexistent", "ltx-2.5-22b-distilled-Q4_K_M.gguf").size() == 3);
  VideoClip vc = default_clip(4, 16000000000LL, false);
  CHECK(vc.w == 448 && vc.h == 256);
  CHECK(default_clip(8, 32000000000LL, true).w == 832);
  CHECK(parse_clip_size("650x390", vc) && vc.w == 640 && vc.h == 384);
  CHECK(!parse_clip_size("4000x4000", vc) && !parse_clip_size("house", vc));
  CHECK(clip_request("Set the video size to 640x384.") == "size 640x384");
  CHECK(clip_request("make videos 5 seconds long") == "length 5");
  CHECK(clip_request("change video length to 3 seconds") == "length 3");
  CHECK(clip_request("reset the video size") == "size auto");
  CHECK(clip_request("make a video of a fox").empty() && clip_request("set the video size to huge").empty());
  auto va = video_args("sd-cli", "/d", "/d/video/ltx-2.5-22b-distilled-Q4_K_M.gguf", "fox", "/o.avi", 4, vc);
  std::string joined;
  for (auto &x : va) joined += x + " ";
  CHECK(joined.find("--llm /d/video/parts/ltx25-gemma4.gguf") != std::string::npos && joined.find("--video-frames 25") != std::string::npos);
  Specs s;
  s.ram_total = 16000000000LL, s.ram_free = 12000000000LL, s.disk_free = 100000000000LL, s.cpus = 4, s.avx2 = true;
  CHECK(suggest_model(video_ladder(), s) == 0);
  std::string a;
  CHECK(addon_request("add video generation", a) && a == "video");
  bool m = false;
  CHECK(audio_request("Generate a sound effect of a dog barking.", m) == "a dog barking" && !m);
  CHECK(audio_request("generate some calm piano music", m) == "calm piano music" && m);
  CHECK(audio_request("generate a playlist of music", m).empty());
  CHECK(audio_request("what is music", m).empty());
  CHECK(audio_kind("stable-audio-3-small-sfx-q8_0.gguf") == "sfx");
  CHECK(audio_kind("stable-audio-3-small-music-q8_0.gguf") == "music");
  CHECK(audio_kind("stable-audio-3-medium-q8_0.gguf").empty());
  CHECK(suggest_model(audio_ladder(), s) == 0);
  CHECK(addon_request("add music generation", a) && a == "audio");
}

static void test_model_requests() {
  ModelRequest r;
  CHECK(model_request("switch the image model to SD-Turbo", r) && r.kind == "image" && r.target == "SD-Turbo" && !r.add);
  CHECK(model_request("Can you add the voice model owner/repo-GGUF?", r) && r.kind == "voice" && r.target == "owner/repo-GGUF" && r.add);
  CHECK(model_request("download a video model", r) && r.kind == "video" && r.target.empty());
  CHECK(model_request("change my chat model", r) && r.kind == "text" && r.target.empty());
  CHECK(model_request("switch models", r) && r.kind == "text" && r.target.empty());
  CHECK(model_request("switch to the Qwen model", r) && r.kind == "text" && r.target == "Qwen");
  CHECK(model_request("use https://example.com/x.gguf as the audio model", r) && r.kind == "audio" && r.target == "https://example.com/x.gguf");
  CHECK(model_request("change the text model to owner/repo on Hugging Face and pick the one that best fits my system", r) && r.kind == "text" && r.target == "owner/repo");
  CHECK(model_request("install a new vision model", r) && r.kind == "vision" && r.target.empty());
  CHECK(model_request("download the music model Stable Audio", r) && r.kind == "audio" && r.target == "Stable Audio");
  CHECK(!model_request("add a new vision model type", r));
  CHECK(!model_request("use a model to predict the weather", r));
  CHECK(!model_request("what model are you", r));
  Specs s;
  s.ram_total = 16000000000LL, s.ram_free = 12000000000LL, s.disk_free = 100000000000LL, s.cpus = 4, s.avx2 = true;
  auto v = suggest_models(chat_ladder(), s);
  CHECK(v.size() == 3 && v[0] == 2);
  CHECK(suggest_models(image_ladder(), s).size() == 3);
  CHECK(pick_projector({{"a.gguf", 1}, {"mmproj-f16.gguf", 1}, {"mmproj-Q8_0.gguf", 1}}) == 2);
}

static void test_addons() {
  std::string a;
  CHECK(addon_request("Add voice", a) && a == "voice");
  CHECK(addon_request("Can you install the vision add-on?", a) && a == "vision");
  CHECK(addon_request("download an image generation model", a) && a == "image");
  CHECK(addon_request("remove the voice add-on", a) && a == "remove voice");
  CHECK(addon_request("Suggest models for my computer", a) && a.empty());
  CHECK(addon_request("Which vision model should I use?", a) && a == "suggest vision");
  CHECK(!addon_request("add a new vision model type", a));
  CHECK(!addon_request("download the text model owner/repo", a));
  CHECK(!addon_request("what is the weather", a));
  Specs s;
  s.ram_total = 16000000000LL, s.ram_free = 12000000000LL, s.disk_free = 100000000000LL, s.cpus = 4, s.avx2 = true;
  CHECK(suggest_model(chat_ladder(), s) == 2);
  CHECK(suggest_model(voice_ladder(), s) == 1);
  s.ram_free = 0;
  CHECK(suggest_model(vision_ladder(), s) == -1);
}

static void test_style() {
  uint32_t c = 0;
  CHECK(parse_color("Orange", c) && c == 0xFFA500);
  CHECK(parse_color("sky blue", c) && c == 0x87CEEB);
  CHECK(parse_color("#ff8800", c) && c == 0xFF8800);
  CHECK(parse_color("#f80", c) && c == 0xFF8800);
  CHECK(parse_color("123abc", c) && c == 0x123ABC);
  CHECK(parse_color("255, 128, 0", c) && c == 0xFF8000);
  CHECK(parse_color("rgb(1,2,3)", c) && c == 0x010203);
  CHECK(parse_color("10 20 30", c) && c == 0x0A141E);
  CHECK(!parse_color("256,0,0", c));
  CHECK(!parse_color("nope", c));
  CHECK(!parse_color("#12", c));
  CHECK(color_hex(0x0A141E) == "#0A141E");
  CHECK(theme_color(0x1C8A3A, 0x30FF60, 0) == 0x1C8A3A);
  CHECK(theme_color(0x30FF60, 0xFF0000, 0xFFFFFF) == 0xFF0000);
  uint32_t d = theme_color(0x010603, 0, 0xFFFFFF);
  CHECK((d & 255) > 240);
}

static void test_filesearch() {
  char tmpl[] = "/tmp/danfsXXXXXX";
  std::string root = mkdtemp(tmpl);
  namespace fs = std::filesystem;
  fs::create_directories(root + "/cfg");
  fs::create_directories(root + "/data");
  fs::create_directories(root + "/notes/.hidden");
  std::ofstream(root + "/notes/trip.md") << "Packing list. The ferry to the island leaves at 9am.";
  std::ofstream(root + "/notes/food.txt") << "Buy bread and milk.";
  std::ofstream(root + "/notes/.hidden/x.txt") << "ferry secret";
  std::ofstream(root + "/outside.txt") << "ferry outside";
  fs::create_symlink(root + "/outside.txt", root + "/notes/link.txt");
  FileSearch f;
  f.load(root + "/cfg", root + "/data");
  CHECK(!f.add("/").empty());
  CHECK(!f.add(root + "/data").empty());
  CHECK(f.add(root + "/notes").empty());
  int n = 0;
  auto h = f.search("ferry island", n);
  CHECK(n == 2 && h.size() == 1 && h[0].path == root + "/notes/trip.md");
  FileSearch g;
  g.load(root + "/cfg", root + "/data");
  CHECK(g.dirs.size() == 1);
  CHECK(g.remove("1") && g.dirs.empty());
  CHECK(files_query("Search my notes for the ferry?") == "the ferry");
  CHECK(files_query("hello").empty());
  fs::remove_all(root);
}

static void test_workflows() {
  char tmpl[] = "/tmp/danwfXXXXXX";
  std::string root = mkdtemp(tmpl);
  Workflows w;
  w.load(root);
  auto st = split_steps("/web weather ;; Summarize {reply} ;; ");
  CHECK(st.size() == 2);
  CHECK(w.put("Morning", st).empty());
  CHECK(!w.put("bad", {"/permissions grant /"}).empty());
  CHECK(!w.put("../x", {"hi"}).empty());
  CHECK(!bad_step("/files add /home").empty());
  Workflows v;
  v.load(root);
  CHECK(v.find("morning") && v.find("morning")->steps.size() == 2);
  CHECK(workflow_request("Run the morning workflow.") == "morning");
  CHECK(workflow_request("run workflow morning") == "morning");
  CHECK(v.remove("morning") && v.list.empty());
  std::filesystem::remove_all(root);
}

static void test_skills() {
  char tmpl[] = "/tmp/danskXXXXXX";
  std::string root = mkdtemp(tmpl);
  Skills k;
  k.load(root);
  CHECK(k.put({"Email", "mail, inbox", "Write short, polite emails.", true}).empty());
  CHECK(k.put({"poem", "", "Rhyme every line.", false}).empty());
  CHECK(!k.put({"../x", "", "hi", true}).empty());
  CHECK(!k.put({"empty", "", " ", true}).empty());
  Skills v;
  v.load(root);
  CHECK(v.list.size() == 2 && v.find("email") && v.find("email")->on);
  CHECK(v.relevant("Check my inbox please") && v.relevant("Check my inbox please")->name == "email");
  CHECK(v.relevant("Write two emails") != nullptr);
  CHECK(v.relevant("Write a poem") == nullptr);
  CHECK(skill_request("Use the email skill.") == "email");
  CHECK(skill_request("use skill poem") == "poem");
  CHECK(skill_request("what is a skill").empty());
  CHECK(bad_step("/skill use email").empty() && !bad_step("/skill delete email").empty());
  CHECK(v.remove("email") && v.list.size() == 1);
  std::filesystem::remove_all(root);
}

static void test_split() {
  auto v = parse_subtasks("1. Write a poem\n2) List three fruits\n- Summarize the news");
  CHECK(v.size() == 3 && v[0] == "Write a poem" && v[1] == "List three fruits" && v[2] == "Summarize the news");
  CHECK(parse_subtasks("[\"one thing\", \"two things\"]").size() == 2);
  CHECK(parse_subtasks("do this; do that").size() == 2);
  CHECK(asks_split("Split this work into subtasks") && !asks_split("hello there"));
}

static void test_specs() {
  const int64_t mb = 1000000;
  Specs s;
  s.ram_total = 16000 * mb, s.ram_free = 12000 * mb, s.disk_free = 100000 * mb, s.cpus = 8, s.avx2 = true;
  std::vector<RepoFile> f = {{"mmproj-x-F16.gguf", 300 * mb}, {"x-Q2_K.gguf", 900 * mb}, {"x-Q4_K_M.gguf", 1500 * mb},
                             {"x-Q6_K.gguf", 2000 * mb}, {"x-Q8_0.gguf", 2600 * mb}, {"x-F16.gguf", 4800 * mb},
                             {"x-Q8_0-00001-of-00002.gguf", 1300 * mb}};
  std::string why;
  CHECK(best_gguf(f, s, why) == 4);
  Specs small = s;
  small.cpus = 2;
  CHECK(best_gguf(f, small, why) == 1);
  small.cpus = 4;
  CHECK(best_gguf(f, small, why) == 3);
  Specs tight = s;
  tight.disk_free = 2600 * mb;
  CHECK(best_gguf(f, tight, why) == 2);
  tight.ram_free = 1000 * mb;
  CHECK(best_gguf(f, tight, why) == -1 && !why.empty());
  CHECK(best_gguf({{"mmproj.gguf", mb}}, s, why) == -1);
  CHECK(mentioned_repo("change the text model to owner/repo on Hugging Face and pick the one that best fits my system.") == "owner/repo");
  CHECK(mentioned_repo("download https://huggingface.co/unsloth/Qwen3-1.7B-GGUF.") == "unsloth/Qwen3-1.7B-GGUF");
  CHECK(mentioned_repo("use game/plan.txt").empty());
  CHECK(mentioned_repo("what is owner/repo on Hugging Face?").empty());
  CHECK(read_specs("/tmp").ram_total > 0);
  const auto &cl = chat_ladder();
  CHECK(best_upgrade(cl, s, "/m/LFM3-1.7B-Q4_K_M.gguf", 1099 * mb) == 3);
  CHECK(best_upgrade(cl, small, "/m/LFM3-1.7B-Q4_K_M.gguf", 1099 * mb) == 2);
  CHECK(best_upgrade(cl, s, "/m/Qwen3.5-9B-Q4_K_M.gguf", 5680 * mb) == -1);
  CHECK(best_upgrade(cl, s, "/m/other.gguf", 3000 * mb) == -1);
  CHECK(best_upgrade(vision_ladder(), s, "", 0) == 2);
  CHECK(best_upgrade(vision_ladder(), tight, "", 0) == -1);
}

static void test_screen_requests() {
  for (const char *request : {"What's on my screen?", "Can you look at the screen?", "Read this screenshot.",
                              "Help me beat the boss on my screen.", "Search the web for the boss on screen.",
                              "What game am I playing?", "Describe the current screen.", "Take a screenshot.",
                              "Give me tips for this boss on my screen."})
    CHECK(asks_screen(request));
  for (const char *request : {"Hello DAN", "What is the capital of France?", "Search the web for Elden Ring tips",
                              "How do I beat Margit?", "What do I do here?", "How do I take a screenshot?",
                              "Explain how to capture my screen.", "What is the best way to take a screenshot?",
                              "Look up a screenshot of Elden Ring.", "Show me a screenshot of Windows.",
                              "How do you take a screenshot?",
                              "What are the best screen settings?", "How do I share my screen?",
                              "How can I share my screen?", "How can I record my screen?",
                              "Do not look at my screen.", "Don't capture the screen.", "Never describe my screen.",
                              "Explain the phrase 'look at my screen'.", "Add a vision model."})
    CHECK(!asks_screen(request));
}

static void test_vision(const std::string &dir) {
  test_screen_requests();
  Vision v;
  v.load(dir, dir);
  v.model = "/m/LFM3-VL-2B-QAD-Q4_0.gguf";
  CHECK(v.current_type().name == "lfm3-vl");
  v.model = "/m/other.gguf";
  CHECK(v.current_type().name == "generic");
  VisionType t;
  t.name = "My VL";
  t.match = "myvl";
  t.prompt = "Point at {target}.";
  t.coords = "0-1";
  CHECK(v.check_type(t).empty() && t.name == "my-vl" && t.coords == "1");
  v.add_type(t);
  v.save();
  Vision w;
  w.load(dir, dir);
  w.model = "/m/MyVL-7B.gguf";
  CHECK(w.current_type().name == "my-vl");
  VisionType bad;
  bad.name = "generic";
  bad.prompt = "x";
  CHECK(!w.check_type(bad).empty());
  bad.name = "z";
  bad.coords = "degrees";
  CHECK(!w.check_type(bad).empty());
  CHECK(w.remove_type("my-vl") && !w.remove_type("generic"));
  std::remove((dir + "/vision.json").c_str());

  VisionType b = *v.find_type("lfm3-vl");
  double x, y;
  CHECK(parse_point("[400, 600, 600, 800]", b, 100, 100, x, y) && std::abs(x - 0.5) < 1e-6 && std::abs(y - 0.7) < 1e-6);
  CHECK(parse_point("<think>[1,2]</think>(250, 500)", b, 100, 100, x, y) && std::abs(x - 0.25) < 1e-6);
  CHECK(!parse_point("I cannot see it.", b, 100, 100, x, y));
  CHECK(!parse_point("[2000, 10]", b, 100, 100, x, y));
  VisionType px = *v.find_type("qwen2.5-vl");
  CHECK(parse_point("{\"bbox_2d\": [100, 50, 300, 150]}", px, 400, 200, x, y) && std::abs(x - 0.5) < 1e-6);
  Image img;
  img.w = 200, img.h = 100;
  img.rgb.assign(200 * 100 * 3, 80);
  Image s = shrink(img, 100);
  CHECK(s.w == 100 && s.h == 50 && s.rgb[0] == 80);
  CHECK(asks_click("Click the Save button") && !asks_click("hello"));
  CHECK(asks_vision("add a new vision model type") && !asks_vision("switch to qwen"));
}

int main(int argc, char **argv) {
  if (argc == 2 && std::string(argv[1]) == "--overlay") {
    test_web();
    test_voice();
    test_screen_requests();
    if (!failures) std::puts("test_tasks --overlay: OK");
    return failures ? 1 : 0;
  }
  char tmpl[] = "/tmp/matrixchat-tasks-XXXXXX";
  std::string dir = mkdtemp(tmpl);
  setenv("HOME", dir.c_str(), 1);

  Tasks ts;
  ts.load(dir);
  std::string err;
  time_t now = 1700000000;
  int a = ts.add("every 30m Check disk space", now, err);
  int b = ts.add("at 09:15 Say good morning", now, err);
  CHECK(a == 1 && b == 2);
  CHECK(ts.add("every 5s too fast", now, err) == 0);
  CHECK(ts.add("at 25:00 nope", now, err) == 0);
  CHECK(ts.add("every 1h", now, err) == 0);
  CHECK(ts.find(a)->next == now + 1800);
  CHECK(ts.find(b)->next > now && ts.find(b)->next <= now + 86400);
  CHECK(!ts.due(now));
  CHECK(ts.due(now + 1800) && ts.due(now + 1800)->id == a);
  ts.find(a)->paused = true;
  CHECK(!ts.due(now + 1800));
  ts.find(a)->paused = false;

  ToolCall call{"list_files", {{"path", "."}}};
  Action act = plan_action(call);
  CHECK(act.error.empty());
  CHECK(!is_approved(*ts.find(a), act));
  ts.find(a)->approved.push_back(action_key(act));
  CHECK(is_approved(*ts.find(a), act));
  CHECK(!is_approved(*ts.find(b), act));
  CHECK(!is_approved(*ts.find(a), plan_action({"list_files", {{"path", "/tmp"}}})));
  ts.enqueue(b, call);
  ts.enqueue(b, call);
  CHECK(ts.queue.size() == 1);
  ts.log(a, "first");
  ts.log(a, "second");
  CHECK(ts.results(a, 1).find("second") != std::string::npos);
  CHECK(ts.results(a, 1).find("first") == std::string::npos);

  ts.find(a)->progress = dir + "/progress.txt";
  ts.find(a)->progress_pinned = true;
  ts.save();
  if (FILE *f = std::fopen((dir + "/progress.txt").c_str(), "w")) {
    std::fputs("step one", f);
    std::fclose(f);
  }
  CHECK(read_progress(dir + "/progress.txt", 100) == "step one");
  CHECK(read_progress(dir + "/progress.txt", 3) == "...one");
  std::remove((dir + "/progress.txt").c_str());

  Tasks again;
  again.load(dir);
  CHECK(again.list.size() == 2 && again.queue.size() == 1);
  CHECK(again.find(a)->progress == dir + "/progress.txt" && again.find(a)->progress_pinned);
  CHECK(again.queue[0].call.args["path"] == ".");
  CHECK(is_approved(*again.find(a), act));
  again.remove(b);
  CHECK(again.list.size() == 1 && again.queue.empty());
  std::string sum = again.summary(time(nullptr) - 3600);
  CHECK(sum.find("Task 1") != std::string::npos && sum.find("second") != std::string::npos);
  CHECK(again.summary(time(nullptr) + 3600).empty());
  CHECK(again.edit(a, "every 2h", now).empty());
  CHECK(again.find(a)->every == 7200 && again.find(a)->next == now + 7200);
  CHECK(is_approved(*again.find(a), act));
  CHECK(again.edit(a, "at 08:30", now).empty());
  CHECK(again.find(a)->every == 0 && again.find(a)->at == 510);
  CHECK(!again.edit(a, "every 5s", now).empty());
  CHECK(!again.edit(a, "", now).empty());
  CHECK(!again.edit(99, "prompt x", now).empty());
  again.enqueue(a, call);
  CHECK(again.edit(a, "prompt Check memory", now).empty());
  CHECK(again.find(a)->prompt == "Check memory");
  CHECK(again.find(a)->approved.empty() && again.queue.empty());
  again.find(a)->approved.push_back(action_key(act));
  CHECK(again.edit(a, "every 1h Check the network", now).empty());
  CHECK(again.find(a)->every == 3600 && again.find(a)->prompt == "Check the network");
  CHECK(again.find(a)->approved.empty());
  again.remove(a);

  CHECK(again.add("now", now, err) == 0);
  int once = again.add("now Write a level idea", now, err);
  CHECK(once > 0 && again.find(once)->prompt == "Write a level idea");
  CHECK(again.due(now) && again.due(now)->id == once);
  Tasks reloaded;
  reloaded.load(dir);
  CHECK(reloaded.find(once) && reloaded.due(now));
  reloaded.advance(*reloaded.find(once), now);
  CHECK(reloaded.find(once)->paused && !reloaded.due(now + 86400 * 2));
  CHECK(describe(*reloaded.find(once)).find("once, done") != std::string::npos);
  reloaded.remove(once);

  CHECK(url_model_name("https://example.com/x/model.gguf?download=1") == "model.gguf");
  CHECK(url_model_name("http://example.com/model.gguf").empty());
  CHECK(url_model_name("https://example.com/model.bin").empty());
  CHECK(hf_repo_id("https://huggingface.co/TheBloke/Foo-GGUF/tree/main") == "TheBloke/Foo-GGUF");
  CHECK(hf_repo_id("owner/name") == "owner/name");
  CHECK(hf_repo_id("../etc").empty());
  CHECK(hf_file_url("o/n", "sub dir/m.gguf") == "https://huggingface.co/o/n/resolve/main/sub%20dir/m.gguf");

  Message u{Role::User, "Hi", 0, ""};
  ChatTemplate alpaca("", "", "<s>", "</s>", "alpaca");
  CHECK(join(alpaca.render("SYS", {&u}, false, false)) == "<s>SYS\n\n### Instruction:\nHi\n\n### Response:\n");
  ChatTemplate vicuna("", "", "<s>", "</s>", "vicuna");
  CHECK(join(vicuna.render("SYS", {&u}, false, false)) == "<s>SYS USER: Hi ASSISTANT:");
  ChatTemplate own("{% for m in messages %}[{{ m.role }}]{{ m.content }}{% endfor %}", "", "", "");
  CHECK(own.format() == "model");
  CHECK(join(own.render("S", {&u}, false, false)) == "[system]S[user]Hi");
  Message bye{Role::User, "Bye", 0, ""};
  CHECK(join(own.render("S", {&bye}, false, false)) == "[system]S[user]Bye");
  ChatTemplate fresh("{% for m in messages %}[{{ m.role }}]{{ m.content }}{% endfor %}", "", "", "");
  CHECK(join(fresh.render("S", {&bye}, false, false)) == join(own.render("S", {&bye}, false, false)));
  ChatTemplate chatml("", "", "<s>", "</s>", "chatml");
  Message reply{Role::Assistant, "Hello", 0, ""};
  chatml.render("S", {&u}, false, false);
  std::vector<const Message *> grown{&u, &reply, &bye};
  ChatTemplate chatml_fresh("", "", "<s>", "</s>", "chatml");
  CHECK(join(chatml.render("S", grown, false, false)) == join(chatml_fresh.render("S", grown, false, false)));
  {
    const char *trims = "{% for m in messages %}<{{ m.role }}>{{ m.content | trim }}</>{% endfor %}<assistant>";
    Message spaced{Role::User, "  Hi\n", 0, ""};
    std::vector<std::string> formats(kFormats.begin() + 1, kFormats.end());
    formats.push_back("");
    for (auto &f : formats)
      for (bool tools : {false, true}) {
        ChatTemplate c(trims, "", "<s>", "</s>", f);
        for (const Message *last : {&u, &spaced, &bye}) {
          c.render("S", grown, tools, false);
          if (last != &spaced) c.render("S", {&u}, tools, false);
          std::vector<const Message *> again{&u, &reply, last};
          ChatTemplate want(trims, "", "<s>", "</s>", f);
          CHECK(join(c.render("S", again, tools, false)) == join(want.render("S", again, tools, false)));
        }
      }
  }
  {
    // Templates that put the system text in the last user turn, or extra text in the first one.
    const char *odd[] = {
        "{% set sys = messages[0].content %}{% for m in messages[1:] %}{% if m.role == 'user' %}[INST]"
        "{% if loop.last %}{{ sys + '\\n\\n' }}{% endif %}{{ m.content }}[/INST]{% else %}{{ m.content }}</s>{% endif %}{% endfor %}",
        "<system>{{ messages[0].content }}</s>{% for m in messages[1:] %}{% if loop.first %}<user>Extra. {{ m.content }}</s>"
        "{% else %}<{{ m.role }}>{{ m.content }}</s>{% endif %}{% endfor %}<assistant>"};
    std::vector<Message> ms;
    for (int i = 0; i < 16; i++) ms.push_back({i % 2 ? Role::Assistant : Role::User, "turn " + std::to_string(i), 0, ""});
    Message probe{Role::User, "z", 0, ""};
    auto span = [&](int a, int b) {
      std::vector<const Message *> v;
      for (int i = a; i < b; i++) v.push_back(&ms[i]);
      return v;
    };
    for (const char *src : odd)
      for (bool tools : {false, true}) {
        ChatTemplate c(src, "", "<s>", "</s>");
        auto same = [&](const std::vector<const Message *> &v) {
          ChatTemplate want(src, "", "<s>", "</s>");
          CHECK(join(c.render("S", v, tools, false)) == join(want.render("S", v, tools, false)));
        };
        for (int k = 1; k <= 9; k += 2) {
          same(span(0, k));
          auto v = span(0, k);
          v.back() = &probe;
          same(v);
        }
        same(span(2, 9));
        same(span(4, 9));
        same(span(10, 13));
        same(span(12, 15));
      }
  }
  {
    // Like gpt-oss, this template drops the text before a tool call once a later reply finishes the task.
    const char *src =
        "{% if tools %}<tools>{{ tools | tojson }}</tools>{% endif %}"
        "{% for m in messages %}{% if m.tool_calls %}{% set ns = namespace(done=false) %}"
        "{% for f in messages[loop.index:] %}{% if f.role == 'assistant' and not f.tool_calls %}{% set ns.done = true %}{% endif %}{% endfor %}"
        "<assistant>{% if not ns.done %}{{ m.content }}{% endif %}{% for c in m.tool_calls %}CALL {{ c.id }} {{ c.function.name }} "
        "{{ c.function.arguments | tojson }}{% endfor %}</s>"
        "{% elif m.role == 'tool' %}<tool {{ m.tool_call_id }}>{{ m.content }}</s>"
        "{% else %}<{{ m.role }}>{{ m.content }}</s>{% endif %}{% endfor %}<assistant>";
    std::string call = "<tool_call>{\"name\": \"read_file\", \"arguments\": {\"path\": \"/tmp/a\"}}</tool_call>";
    std::vector<Message> ms;
    ms.reserve(100);
    auto add = [&](Role r, const std::string &s) { ms.push_back({r, s, 0, ""}); return (const Message *)&ms.back(); };
    auto u = [&] { return add(Role::User, "ask " + std::to_string(ms.size())); };
    auto r = [&] { return add(Role::Assistant, "reply " + std::to_string(ms.size())); };
    ChatTemplate c(src, "", "<s>", "</s>");
    auto same = [&](const std::vector<const Message *> &v) {
      ChatTemplate want(src, "", "<s>", "</s>");
      CHECK(join(c.render("S", v, true, false)) == join(want.render("S", v, true, false)));
    };
    std::vector<const Message *> v{u()};
    same(v);
    for (int i = 0; i < 4; i++) {
      v.push_back(r()), v.push_back(u());
      same(v);
      auto w = v;
      w.back() = u();
      same(w);
      same(v);
    }
    v.push_back(r());
    same(v);
    v.back() = add(Role::Assistant, call);
    CHECK(join(c.render("S", v, true, false)).find("CALL call1 read_file") != std::string::npos);
    same(v);
    v.back() = add(Role::Assistant, "<think>hm</think>done");
    same(v);
    std::vector<const Message *> q{u()};
    for (int i = 0; i < 5; i++) {
      q.push_back(add(Role::Assistant, "Looking.\n" + call));
      q.push_back(add(Role::Tool, "contents"));
      q.push_back(u());
      same(q);
      q.push_back(r()), q.push_back(u());
      same(q);
      q.push_back(r()), q.push_back(u());
      same(q);
    }
    same(std::vector<const Message *>(q.begin() + 7, q.end()));
  }
  CHECK(guess_format("vicuna-7b-v1.5.Q4_K_M.gguf") == "vicuna");

  test_markers();
  test_threads();
  test_todo();
  test_switch_model();
  test_done_actions();
  test_edit_tool(dir);
  test_build_progress();
  test_guess();
  test_prebuilt(dir);
  test_update(dir);
  test_peers(dir);
  test_split();
  test_web();
  test_upload();
  test_voice();
  test_imagegen();
  test_mediagen();
  test_custom();
  test_datasets();
  test_persona();
  test_brave();
  test_theme();
  test_editor();
  test_upgrade();
  test_addons();
  test_model_requests();
  test_style();
  test_filesearch();
  test_workflows();
  test_skills();
  test_specs();
  test_vision(dir);
  {
    {
      std::vector<float> pcm(1000 * 100, 0.5f);
      CHECK(audio_cut(pcm.data(), 60000, 0, 1000) == 60000);
      for (int i = 53000; i < 53500; i++) pcm[i] = 0;
      size_t cut = audio_cut(pcm.data(), pcm.size(), 0, 1000);
      CHECK(cut > 53000 && cut < 53500 && audio_cut(pcm.data(), pcm.size(), cut, 1000) == pcm.size());
      std::vector<float> hour(100 * 3600, 0.1f);
      for (size_t at = 0; at < hour.size();) {
        size_t next = audio_cut(hour.data(), hour.size(), at, 100);
        CHECK(next > at && next - at <= 6000);
        if (next <= at) break;
        at = next;
      }
      std::string joined;
      join_transcript(joined, "One."), join_transcript(joined, ""), join_transcript(joined, "Two.");
      CHECK(joined == "One. Two.");
      joined = "你好";
      join_transcript(joined, "世界");
      CHECK(joined == "你好世界");
    }
    CHECK(!speech_ready(1.0, 0.2, 10) && speech_ready(2.0, 1.0, 10));
    CHECK(!speech_ready(4.0, 6.4, 16) && speech_ready(10.0, 16.0, 16));
    CHECK(speech_length("Call 5551234") > speech_length("Call someone"));
    std::string d = dir + "/matrixchat.desktop";
    std::ofstream(d) << "[Desktop Entry]\nName=MatrixChat\nExec=\"matrixchat\"\n";
    CHECK(rename_menu_entry(d));
    std::stringstream ss;
    ss << std::ifstream(d).rdbuf();
    CHECK(ss.str() == "[Desktop Entry]\nName=DAN\nExec=\"matrixchat\"\nStartupWMClass=DAN\n");
    CHECK(!rename_menu_entry(d));
    std::ofstream(d) << "[Desktop Entry]\nName=Matrix Chat\nStartupWMClass=matrixchat\n[Desktop Action x]\nName=MatrixChat\n";
    CHECK(rename_menu_entry(d));
    std::stringstream s2;
    s2 << std::ifstream(d).rdbuf();
    CHECK(s2.str() == "[Desktop Entry]\nName=DAN\nStartupWMClass=DAN\n[Desktop Action x]\nName=MatrixChat\n");
    std::ofstream(d) << "[Desktop Entry]\nName=Mine\n[Desktop Action x]\nName=x\n";
    CHECK(rename_menu_entry(d));
    std::stringstream s3;
    s3 << std::ifstream(d).rdbuf();
    CHECK(s3.str() == "[Desktop Entry]\nName=Mine\nStartupWMClass=DAN\n[Desktop Action x]\nName=x\n");
    CHECK(shown_branch("cursor/matrix-chat-3104").empty() && shown_branch("main") == "main");
    std::remove(d.c_str());
  }
  std::remove((dir + "/tasks.json").c_str());
  rmdir(dir.c_str());
  if (failures) return 1;
  std::puts("all task tests passed");
  return 0;
}
