#include "chat.h"
#include "models.h"
#include "tasks.h"

#include <cstdio>
#include <cstdlib>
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

int main() {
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
  again.remove(a);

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
  CHECK(guess_format("vicuna-7b-v1.5.Q4_K_M.gguf") == "vicuna");

  std::remove((dir + "/tasks.json").c_str());
  rmdir(dir.c_str());
  if (failures) return 1;
  std::puts("all task tests passed");
  return 0;
}
