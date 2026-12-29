#pragma once
#include <atomic>
#include <chrono>
#include <deque>
#include <initializer_list>
#include <vector>
#include <mutex>
#include <string>
#include <thread>

// Where this copy of the app was installed from.
struct Install {
  std::string repo, branch, remote, upstream, commit, previous;
};

// Reads the install record written by setup.sh, or infers one for a binary run from its build folder.
Install load_install(const std::string &data_dir, const std::string &exe);
void save_install(const std::string &data_dir, const Install &in);
std::string self_exe();
// Renames an older MatrixChat menu entry to DAN. Returns true if it changed the file.
bool rename_menu_entry(const std::string &desktop);

enum class UpdateState { Idle, Checking, Building, Ready };

// Follows a build from the lines make or Ninja prints.
struct BuildProgress {
  int total = 0, started = 0, jobs = 1;
  double total_cost = 0, started_cost = 0;
  bool shaders = false, linking = false;
  std::string line;
  std::deque<double> running;

  void clear();
  // `dry` output only counts the files that will be built.
  void feed(const char *p, size_t n, bool dry);
  // For example "42%, file 120 of 273, about 6 min left".
  std::string text(int secs) const;

 private:
  void read_line(bool dry);
};

// Checks for and installs updates from the branch the app was installed from.
class Updater {
 public:
  ~Updater();
  void init(const std::string &data_dir, const std::string &exe);
  // The GPU backend of the running copy, or "" for none.
  void set_gpu(const std::string &gpu) { gpu_ = gpu.empty() ? "off" : gpu; }
  // For tests: download prebuilt updates from `url` and trust `key`.
  void set_releases(const std::string &url, const std::string &key) { releases_ = url, key_ = key; }
  void check();
  // Starts an update in the background. Returns "" or why it cannot start.
  std::string start(bool add_gpu = false);
  // Rebuilds the installed version with another GPU backend. Returns "" or why it cannot start.
  std::string rebuild(const std::string &gpu);
  // Puts the previous version back. Returns "" or an error.
  std::string rollback();
  UpdateState state() const { return state_; }
  std::string progress();
  // Returns a finished job's message, or "" if there is none. `installed` is set after a successful update.
  std::string poll(bool &installed);
  const std::string &exe() const { return exe_; }
  const Install &install() const { return in_; }

 private:
  void do_check();
  void do_update(const std::string &gpu = "");
  void finish(const std::string &msg, bool installed);
  void stage(const std::string &s);
  bool build(const std::vector<std::string> &conf);
  // Downloads and checks a prebuilt update into `file`. Returns "" or why there is none.
  std::string fetch_prebuilt(const std::string &commit, const std::string &gpu, const std::string &file);
  void on_build(const char *p, size_t n, bool dry);
  int git(std::initializer_list<std::string> args, std::string &out, int timeout = 60);
  int run(const std::vector<std::string> &args, std::string &out, int timeout, bool log = false);
  std::string verify_repo();

  std::string data_dir_, exe_, log_;
  Install in_;
  std::thread thread_;
  std::atomic<UpdateState> state_{UpdateState::Idle};
  std::atomic<bool> cancel_{false};
  std::mutex mu_;
  std::string stage_, message_;
  bool installed_ = false;
  bool add_gpu_ = false;
  std::string gpu_, releases_, key_;
  bool building_ = false;
  BuildProgress progress_;
  std::chrono::steady_clock::time_point build_start_;
};
