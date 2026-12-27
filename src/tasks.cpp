#include "tasks.h"
#include "json.h"
#include "store.h"

#include <algorithm>
#include <cstdio>
#include <cstdlib>
#include <fstream>
#include <sstream>

using json = common_json;

static time_t next_daily(int at, time_t now) {
  struct tm tm;
  localtime_r(&now, &tm);
  tm.tm_hour = at / 60;
  tm.tm_min = at % 60;
  tm.tm_sec = 0;
  tm.tm_isdst = -1;
  time_t t = mktime(&tm);
  if (t <= now) {
    tm.tm_mday += 1;
    tm.tm_isdst = -1;
    t = mktime(&tm);
  }
  return t;
}

static std::string stamp(time_t t) {
  struct tm tm;
  localtime_r(&t, &tm);
  char b[32];
  strftime(b, sizeof b, "%Y-%m-%d %H:%M", &tm);
  return b;
}

void Tasks::load(const std::string &data_dir) {
  dir = data_dir;
  list.clear();
  queue.clear();
  std::ifstream f(dir + "/tasks.json");
  if (!f) return;
  std::stringstream ss;
  ss << f.rdbuf();
  try {
    json j = json::parse(ss.str());
    const json &ts = j.at("tasks");
    for (size_t i = 0; i < ts.size(); i++) {
      const json &o = ts[i];
      Task t;
      t.id = o.value("id", 0);
      t.every = o.value("every", 0);
      t.at = o.value("at", -1);
      t.paused = o.value("paused", false);
      t.next = (time_t)o.value("next", (long long)0);
      t.prompt = o.value("prompt", "");
      t.progress = o.value("progress", "");
      t.progress_pinned = o.value("progress_pinned", false);
      if (!t.progress_pinned) t.progress.clear();
      t.todo_plan = o.value("todo_plan", "");
      t.todo_dir = o.value("todo_dir", "");
      t.todo_ext = o.value("todo_ext", "");
      t.todo_edit = o.value("todo_edit", true);
      t.failures = o.value("failures", 0);
      if (o.contains("approved")) t.approved = o.at("approved").get<std::vector<std::string>>();
      if (t.id > 0 && !find(t.id) && !t.prompt.empty() && (t.every >= 60 || (t.every == 0 && t.at >= -1 && t.at < 1440)))
        list.push_back(t);
    }
    if (j.contains("queue")) {
      const json &q = j.at("queue");
      for (size_t i = 0; i < q.size(); i++) {
        Queued e;
        e.task = q[i].value("task", 0);
        e.call.name = q[i].value("tool", "");
        const json &args = q[i].at("args");
        for (const auto &[k, v] : args.items()) e.call.args[k] = v.get<std::string>();
        if (find(e.task)) queue.push_back(e);
      }
    }
  } catch (const std::exception &e) {
    std::fprintf(stderr, "matrixchat: could not read tasks: %s\n", e.what());
  }
}

void Tasks::save() {
  json ts = json::array();
  for (auto &t : list) {
    json o = json::object({{"id", t.id}, {"every", t.every}, {"at", t.at}, {"paused", t.paused},
                           {"next", (long long)t.next}, {"prompt", t.prompt}, {"progress", t.progress}, {"progress_pinned", t.progress_pinned}});
    if (!t.todo_plan.empty()) {
      o["todo_plan"] = t.todo_plan;
      o["todo_dir"] = t.todo_dir;
      o["todo_ext"] = t.todo_ext;
      o["todo_edit"] = t.todo_edit;
    }
    if (t.failures) o["failures"] = t.failures;
    json ap = json::array();
    for (auto &a : t.approved) ap.push_back(a);
    o["approved"] = ap;
    ts.push_back(o);
  }
  json q = json::array();
  for (auto &e : queue) {
    json o = json::object({{"task", e.task}, {"tool", e.call.name}});
    json args = json::object();
    for (auto &kv : e.call.args) args[kv.first] = kv.second;
    o["args"] = args;
    q.push_back(o);
  }
  json root = json::object();
  root["tasks"] = ts;
  root["queue"] = q;
  std::string p = dir + "/tasks.json";
  {
    std::ofstream f(p + ".tmp", std::ios::trunc);
    f << root.dump_safe(1) << "\n";
  }
  std::rename((p + ".tmp").c_str(), p.c_str());
}

Task *Tasks::find(int id) {
  for (auto &t : list)
    if (t.id == id) return &t;
  return nullptr;
}

// Parses "every 30m" or "at 09:00" into t's schedule.
static bool parse_schedule(const std::string &kind, const std::string &when, Task &t, std::string &error) {
  if (kind == "every") {
    char *end = nullptr;
    long n = std::strtol(when.c_str(), &end, 10);
    std::string unit = end;
    long mul = unit == "s" ? 1 : unit == "m" || unit == "min" ? 60 : unit == "h" ? 3600 : unit == "d" ? 86400 : 0;
    if (n <= 0 || !mul || n > 366L * 86400 / mul) {
      error = "Use an interval like 30m, 2h or 1d.";
      return false;
    }
    if (n * mul < 60) {
      error = "The shortest interval is 1 minute.";
      return false;
    }
    t.every = (int)(n * mul);
    t.at = -1;
  } else if (kind == "at") {
    int h = -1, m = -1;
    char extra;
    if (std::sscanf(when.c_str(), "%d:%d%c", &h, &m, &extra) != 2 || h < 0 || h > 23 || m < 0 || m > 59) {
      error = "Use a 24-hour time like 09:30.";
      return false;
    }
    t.every = 0;
    t.at = h * 60 + m;
  } else {
    error = "Usage: /task every 30m <prompt>, /task at 09:00 <prompt> or /task now <prompt>";
    return false;
  }
  return true;
}

int Tasks::add(const std::string &spec, time_t now, std::string &error) {
  std::istringstream in(spec);
  std::string kind, when;
  in >> kind >> when;
  std::string prompt;
  std::getline(in, prompt);
  prompt = trim(prompt);
  kind = lower(kind);
  when = lower(when);
  Task t;
  if (kind == "now") {
    size_t k = trim(spec).find_first_of(" \t");
    prompt = k == std::string::npos ? "" : trim(trim(spec).substr(k));
  } else if (!parse_schedule(kind, when, t, error)) {
    return 0;
  }
  if (prompt.empty()) {
    error = "Add the prompt to run after the schedule.";
    return 0;
  }
  for (auto &o : list) t.id = std::max(t.id, o.id);
  t.id++;
  t.prompt = prompt;
  advance(t, now);
  if (kind == "now") t.paused = false;
  list.push_back(t);
  save();
  return t.id;
}

std::string Tasks::edit(int id, const std::string &spec, time_t now) {
  Task *t = find(id);
  if (!t) return "No such task.";
  std::string s = trim(spec);
  size_t sp = s.find(' ');
  std::string kind = lower(s.substr(0, sp));
  std::string rest = sp == std::string::npos ? "" : trim(s.substr(sp + 1));
  if ((kind == "every" || kind == "at") && (rest.empty() || (rest[0] >= '0' && rest[0] <= '9'))) {
    std::istringstream in(rest);
    std::string when, prompt;
    in >> when;
    std::getline(in, prompt);
    prompt = trim(prompt);
    Task next = *t;
    std::string error;
    if (!parse_schedule(kind, lower(when), next, error)) return error;
    bool once = t->every == 0 && t->at < 0;
    t->every = next.every;
    t->at = next.at;
    if (once) t->paused = false;
    advance(*t, now);
    if (!prompt.empty()) set_prompt(*t, prompt);
  } else {
    std::string prompt = kind == "prompt" ? rest : s;
    if (prompt.empty()) return "Usage: /task edit <n> prompt <text>, /task edit <n> every 30m or /task edit <n> at 09:00";
    set_prompt(*t, prompt);
  }
  save();
  return "";
}

static std::string schedule_of(const Task &t) {
  char b[32];
  if (t.every == 0 && t.at < 0) return "once";
  if (t.every > 0) {
    if (t.every % 86400 == 0) std::snprintf(b, sizeof b, "every %dd", t.every / 86400);
    else if (t.every % 3600 == 0) std::snprintf(b, sizeof b, "every %dh", t.every / 3600);
    else if (t.every % 60 == 0) std::snprintf(b, sizeof b, "every %dm", t.every / 60);
    else std::snprintf(b, sizeof b, "every %ds", t.every);
  } else {
    std::snprintf(b, sizeof b, "at %02d:%02d", t.at / 60, t.at % 60);
  }
  return b;
}

static bool is_digit(char c) { return c >= '0' && c <= '9'; }

// Reads a schedule written loosely by a model into t.
static bool loose_schedule(const std::string &text, Task &t, std::string &error) {
  std::string s = lower(trim(text));
  while (!s.empty() && (s.back() == '.' || s.back() == '"')) s.pop_back();
  if (!s.empty() && s[0] == '"') s.erase(0, 1);
  std::string w;
  for (char c : s) {
    if (c == ',' || c == '\n' || c == '\t') c = ' ';
    if (c == ' ' && (w.empty() || w.back() == ' ')) continue;
    w += c;
  }
  w = trim(w);
  auto drop = [&](const char *p) {
    std::string pre = p;
    if (w.rfind(pre, 0) == 0) w = trim(w.substr(pre.size()));
  };
  for (const char *p : {"run ", "runs ", "to "}) drop(p);
  for (const char *p : {"daily at ", "every day at ", "each day at ", "once a day at "}) {
    std::string pre = p;
    if (w.rfind(pre, 0) == 0) w = "at " + trim(w.substr(pre.size()));
  }
  for (const char *p : {" every day", " daily", " each day"}) {
    std::string suf = p;
    if (w.size() > suf.size() && w.compare(w.size() - suf.size(), suf.size(), suf) == 0) w.resize(w.size() - suf.size());
  }
  if (w == "hourly" || w == "every hour" || w == "once an hour") w = "every 1h";
  if (w == "daily" || w == "every day" || w == "once a day") w = "every 1d";
  if (w == "every minute") w = "every 1m";
  if (w == "weekly" || w == "every week") w = "every 7d";

  std::string clock = w.rfind("at ", 0) == 0 ? trim(w.substr(3)) : w;
  bool ampm = clock.size() > 2 && (clock.compare(clock.size() - 2, 2, "am") == 0 || clock.compare(clock.size() - 2, 2, "pm") == 0);
  if (!clock.empty() && is_digit(clock[0]) && (clock.find(':') != std::string::npos || ampm || w.rfind("at ", 0) == 0)) {
    std::string c;
    for (char ch : clock)
      if (ch != ' ' && ch != '.') c += ch;
    bool pm = false, half = false;
    if (c.size() > 2 && (c.compare(c.size() - 2, 2, "am") == 0 || c.compare(c.size() - 2, 2, "pm") == 0)) {
      pm = c[c.size() - 2] == 'p';
      half = true;
      c.resize(c.size() - 2);
    }
    if (c.find(':') == std::string::npos) c += ":00";
    int h = -1, m = -1;
    char extra;
    if (std::sscanf(c.c_str(), "%d:%d%c", &h, &m, &extra) != 2 || (half && (h < 1 || h > 12))) {
      error = "Use a time like at 09:30.";
      return false;
    }
    if (half) h = h % 12 + (pm ? 12 : 0);
    return parse_schedule("at", std::to_string(h) + ":" + std::to_string(m), t, error);
  }

  drop("every ");
  drop("each ");
  std::string num, unit;
  size_t i = 0;
  while (i < w.size() && is_digit(w[i])) num += w[i++];
  unit = trim(w.substr(i));
  std::string u;
  if (unit == "s" || unit == "sec" || unit == "secs" || unit == "second" || unit == "seconds") u = "s";
  else if (unit == "m" || unit == "min" || unit == "mins" || unit == "minute" || unit == "minutes") u = "m";
  else if (unit == "h" || unit == "hr" || unit == "hrs" || unit == "hour" || unit == "hours") u = "h";
  else if (unit == "d" || unit == "day" || unit == "days") u = "d";
  if (num.empty() || num.size() > 6 || u.empty()) {
    error = "Use a schedule like every 30m, every 2h or at 09:00.";
    return false;
  }
  return parse_schedule("every", num + u, t, error);
}

static std::string arg_of(const ToolCall &call, const char *name) {
  auto it = call.args.find(name);
  return it == call.args.end() ? "" : trim(it->second);
}

static bool unset(const std::string &v) {
  std::string l = lower(v);
  for (const char *n : {"", "none", "null", "unchanged", "same", "keep", "n/a", "-", "current"})
    if (l == n) return true;
  return false;
}

Action Tasks::plan_edit(const ToolCall &call) {
  Action act;
  act.tool = kEditTask;
  auto fail = [&](const std::string &e) {
    act.error = e;
    return act;
  };
  std::string id = lower(arg_of(call, "task"));
  for (const char *p : {"task", "#", " "})
    while (id.rfind(p, 0) == 0) id.erase(0, std::string(p).size());
  if (id.empty() || id.size() > 6 || id.find_first_not_of("0123456789") != std::string::npos)
    return fail("Give the number of the task to change.");
  Task *t = find(std::atoi(id.c_str()));
  if (!t) return fail("There is no task " + id + ".");

  std::string prompt = arg_of(call, "prompt"), sched = arg_of(call, "schedule");
  if (unset(prompt)) prompt.clear();
  if (unset(sched)) sched.clear();
  if (prompt.size() > 2000) return fail("That prompt is too long.");
  for (unsigned char c : prompt)
    if ((c < 0x20 && c != '\n' && c != '\t') || c == 0x7f) return fail("That prompt has unsupported characters.");
  if (prompt == t->prompt) prompt.clear();

  std::string next_sched;
  if (!sched.empty()) {
    Task n = *t;
    std::string error;
    if (!loose_schedule(sched, n, error)) return fail(error);
    if (n.every != t->every || n.at != t->at) next_sched = schedule_of(n);
  }
  if (prompt.empty() && next_sched.empty()) return fail("That would not change task " + id + ".");

  act.a = std::to_string(t->id);
  act.b = prompt;
  act.c = next_sched;
  std::string o = "Change task " + act.a + ".\n";
  if (!prompt.empty()) o += "\nCurrent prompt:\n" + t->prompt + "\n\nNew prompt:\n" + prompt + "\n";
  else o += "\nPrompt (unchanged):\n" + t->prompt + "\n";
  if (!next_sched.empty()) o += "\nCurrent schedule: " + schedule_of(*t) + "\nNew schedule: " + next_sched + "\n";
  else o += "\nSchedule (unchanged): " + schedule_of(*t) + "\n";
  if (!prompt.empty()) o += "\nThis task's standing approvals will be cleared.";
  act.summary = trim(o);
  return act;
}

std::string Tasks::apply_edit(const Action &act, time_t now) {
  if (act.tool != kEditTask || !act.error.empty()) return "Error: invalid task change.";
  Action again = plan_edit({kEditTask, {{"task", act.a}, {"prompt", act.b}, {"schedule", act.c}}});
  if (!again.error.empty() || again.summary != act.summary) return "Error: the task changed before you confirmed.";
  Task *t = find(std::atoi(act.a.c_str()));
  if (!act.c.empty()) {
    std::string err = edit(t->id, act.c, now);
    if (!err.empty()) return "Error: " + err;
  }
  if (!act.b.empty()) set_prompt(*t, act.b);
  save();
  return "Updated task " + describe(*t) + (act.b.empty() ? "" : "\nIts standing approvals were cleared.");
}

std::string Tasks::listing() const {
  std::string o;
  for (auto &t : list) {
    std::string p = t.prompt.size() > 300 ? t.prompt.substr(0, 300) + "..." : t.prompt;
    std::string l = std::to_string(t.id) + ". [" + schedule_of(t) + (t.paused ? ", paused" : "") + "] " + p + "\n";
    if (o.size() + l.size() > 2400) {
      o += "...\n";
      break;
    }
    o += l;
  }
  return o;
}

static std::string padded_words(const std::string &text) {
  std::string l = " ";
  for (unsigned char c : lower(text)) {
    if ((c >= 'a' && c <= 'z') || is_digit((char)c) || c >= 0x80) l += (char)c;
    else if (l.back() != ' ') l += ' ';
  }
  return l + ' ';
}

bool about_tasks(const std::string &text, const std::vector<Task> &list) {
  if (list.empty()) return false;
  std::string l = padded_words(text);
  for (const char *w : {"task", "tasks", "reminder", "reminders", "schedule", "reschedule", "scheduled", "recurring"})
    if (l.find(std::string(" ") + w + " ") != std::string::npos) return true;
  return false;
}

bool asks_change(const std::string &text) {
  std::string l = padded_words(text);
  for (const char *w : {"change", "edit", "update", "modify", "alter", "adjust", "set", "make", "move", "switch",
                        "replace", "reschedule", "rename", "rewrite", "instead", "increase", "decrease", "reduce",
                        "shorten", "lengthen", "push", "shift", "swap", "turn", "fix", "correct", "should",
                        "every", "daily", "hourly", "at"})
    if (l.find(std::string(" ") + w + " ") != std::string::npos) return true;
  return false;
}

void Tasks::set_prompt(Task &t, const std::string &prompt) {
  if (prompt == t.prompt) return;
  t.prompt = prompt;
  t.failures = 0;
  // Approvals were given for the old prompt.
  t.approved.clear();
  int id = t.id;
  queue.erase(std::remove_if(queue.begin(), queue.end(), [&](const Queued &q) { return q.task == id; }), queue.end());
}

void Tasks::advance(Task &t, time_t now) {
  if (t.every == 0 && t.at < 0) {
    t.paused = true;  // a one-off task runs once
    t.next = now;
    return;
  }
  t.next = t.every > 0 ? now + t.every : next_daily(t.at, now);
}

Task *Tasks::due(time_t now) {
  Task *best = nullptr;
  for (auto &t : list)
    if (!t.paused && t.next <= now && (!best || t.next < best->next)) best = &t;
  return best;
}

void Tasks::remove(int id) {
  list.erase(std::remove_if(list.begin(), list.end(), [&](const Task &t) { return t.id == id; }), list.end());
  queue.erase(std::remove_if(queue.begin(), queue.end(), [&](const Queued &q) { return q.task == id; }),
              queue.end());
  std::remove((dir + "/task-" + std::to_string(id) + ".log").c_str());
  save();
}

void Tasks::enqueue(int id, const ToolCall &call) {
  if (call.name == kEditTask) return;
  for (auto &q : queue)
    if (q.task == id && q.call.name == call.name && q.call.args == call.args) return;
  queue.push_back({id, call});
  if (queue.size() > 20) queue.erase(queue.begin());
  save();
}

void Tasks::log(int id, const std::string &text) {
  std::string p = dir + "/task-" + std::to_string(id) + ".log";
  std::ofstream f(p, std::ios::app);
  f << "\x1e" << stamp(time(nullptr)) << "\n" << text << "\n";
  // Keep long-running task logs from growing without bound.
  if (f.tellp() > (std::streamoff)(512 << 10)) {
    f.close();
    std::ifstream in(p);
    std::stringstream ss;
    ss << in.rdbuf();
    std::string all = ss.str();
    size_t cut = all.find('\x1e', all.size() / 2);
    if (cut == std::string::npos) return;
    std::ofstream(p + ".tmp", std::ios::trunc) << all.substr(cut);
    std::rename((p + ".tmp").c_str(), p.c_str());
  }
}

static int count_of(const std::string &s, const std::string &w) {
  int n = 0;
  for (size_t i = s.find(w); i != std::string::npos; i = s.find(w, i + w.size())) n++;
  return n;
}

std::string Tasks::summary(time_t since) {
  std::string from = stamp(since), out;
  for (auto &t : list) {
    std::ifstream f(dir + "/task-" + std::to_string(t.id) + ".log");
    std::stringstream ss;
    ss << f.rdbuf();
    std::string all = ss.str(), last, last_when;
    int runs = 0, actions = 0, failed = 0, waiting = 0;
    for (size_t b = all.find('\x1e'); b != std::string::npos;) {
      size_t e = all.find('\x1e', b + 1);
      std::string entry = all.substr(b + 1, e == std::string::npos ? std::string::npos : e - b - 1);
      b = e;
      std::string when = entry.substr(0, 16);
      if (when < from) continue;
      std::string body = trim(entry.substr(std::min<size_t>(entry.size(), 16)));
      if (body.rfind("Ran: ", 0) == 0) actions++;
      else if (body.rfind("Declined: ", 0) != 0 && body.rfind("Action failed: ", 0) != 0) runs++;
      actions += count_of(body, "Ran permitted action: ") + count_of(body, "Ran approved action: ");
      failed += count_of(body, "Action failed");
      waiting += count_of(body, "Waiting for your approval: ");
      last = body;
      last_when = when;
    }
    if (!runs) continue;
    std::string prompt = t.prompt.size() > 60 ? t.prompt.substr(0, 60) + "..." : t.prompt;
    out += "\n\nTask " + std::to_string(t.id) + " (" + prompt + "): " + std::to_string(runs) + " run(s), " +
           std::to_string(actions) + " action(s)";
    if (failed) out += ", " + std::to_string(failed) + " failed";
    if (waiting) out += ", " + std::to_string(waiting) + " asked for approval";
    if (last.rfind("Ran ", 0) == 0 && last.find('\n') != std::string::npos) last = last.substr(last.rfind('\n') + 1);
    if (last.size() > 240) {
      size_t k = last.size() - 240;
      while (k < last.size() && ((unsigned char)last[k] & 0xC0) == 0x80) k++;
      last = "..." + last.substr(k);
    }
    out += "\nLatest at " + last_when + ": " + last;
    const std::string &file = t.todo_plan.empty() ? t.progress : t.todo_plan;
    if (!file.empty()) {
      std::string p = read_progress(file, 240);
      if (!p.empty()) out += "\nProgress in " + file + ":\n" + trim(p);
    }
  }
  return out.empty() ? "" : "Task summary since " + from + ":" + out;
}

std::string Tasks::results(int id, int count) {
  std::ifstream f(dir + "/task-" + std::to_string(id) + ".log");
  std::stringstream ss;
  ss << f.rdbuf();
  std::string all = ss.str();
  std::vector<std::string> entries;
  for (size_t b = all.find('\x1e'); b != std::string::npos;) {
    size_t e = all.find('\x1e', b + 1);
    entries.push_back(trim(all.substr(b + 1, e == std::string::npos ? std::string::npos : e - b - 1)));
    b = e;
  }
  std::string out;
  for (size_t i = entries.size() > (size_t)count ? entries.size() - count : 0; i < entries.size(); i++)
    out += (out.empty() ? "" : "\n\n") + entries[i];
  return out;
}

std::string describe(const Task &t) {
  char when[32];
  if (t.every == 0 && t.at < 0) {
    std::snprintf(when, sizeof when, "once");
  } else if (t.every > 0) {
    if (t.every % 86400 == 0) std::snprintf(when, sizeof when, "every %dd", t.every / 86400);
    else if (t.every % 3600 == 0) std::snprintf(when, sizeof when, "every %dh", t.every / 3600);
    else if (t.every % 60 == 0) std::snprintf(when, sizeof when, "every %dm", t.every / 60);
    else std::snprintf(when, sizeof when, "every %ds", t.every);
  } else {
    std::snprintf(when, sizeof when, "daily at %02d:%02d", t.at / 60, t.at % 60);
  }
  bool once = t.every == 0 && t.at < 0;
  std::string s = std::to_string(t.id) + ". [" + when +
                  (once ? (t.paused ? ", done" : ", queued") : t.paused ? ", paused" : ", next " + stamp(t.next)) + "] " +
                  t.prompt;
  if (!t.progress.empty()) s += " (progress file " + t.progress + ")";
  if (!t.todo_plan.empty())
    s += " (to-do mode: " + t.todo_plan + " -> " + t.todo_dir + "/*" + t.todo_ext + (t.todo_edit ? "" : ", list locked") + ")";
  if (!t.approved.empty()) s += " (" + std::to_string(t.approved.size()) + " approved action(s))";
  return s;
}

std::string action_key(const Action &a) {
  std::string k;
  auto put = [&](const std::string &s) { k += std::to_string(s.size()) + ":" + s; };
  put(a.tool);
  put(a.summary);
  put(a.a);
  put(a.b);
  if (!a.c.empty()) put(a.c);
  put(a.detach ? "1" : "0");
  for (auto &s : a.argv) put(s);
  return k;
}

bool is_approved(const Task &t, const Action &a) {
  if (!a.error.empty() || a.tool == kEditTask) return false;
  std::string k = action_key(a);
  return std::find(t.approved.begin(), t.approved.end(), k) != t.approved.end();
}

static std::string call_key(const ToolCall &c) {
  std::string k = c.name;
  for (auto &kv : c.args) k += "\x1f" + kv.first + "\x1e" + trim(kv.second);
  return k;
}

static std::string operand_key(const Action &a) {
  std::string k = a.tool + "\x1f" + a.a + "\x1f" + a.b + "\x1f" + a.c;
  for (auto &s : a.argv) k += "\x1f" + s;
  return k;
}

void DoneActions::add(const ToolCall &call, const Action &act, const std::string &result) {
  list.push_back({call_key(call), operand_key(act), result});
}

const std::string *DoneActions::find(const ToolCall &call, const Action &act) const {
  std::string c = call_key(call), a = operand_key(act);
  for (auto &e : list)
    if (e.call == c || (act.error.empty() && e.action == a)) return &e.result;
  return nullptr;
}

std::string read_progress(const std::string &path, size_t max_bytes) {
  if (path.empty() || !file_exists(path)) return "";
  std::ifstream f(path, std::ios::binary | std::ios::ate);
  if (!f) return "";
  std::streamoff size = f.tellg();
  if (size <= 0) return "";
  size_t n = (size_t)std::min<std::streamoff>(size, (std::streamoff)max_bytes);
  f.seekg(size - (std::streamoff)n);
  std::string s(n, '\0');
  f.read(&s[0], n);
  if (s.find('\0') != std::string::npos) return "";
  if ((size_t)size > n) {
    size_t k = 0;
    while (k < s.size() && ((unsigned char)s[k] & 0xC0) == 0x80) k++;
    s = "..." + s.substr(k);
  }
  return s;
}
