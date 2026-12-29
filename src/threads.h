#pragma once
#include <algorithm>

// Picks between all CPU cores and one fewer while a reply is generated.
// llama.cpp's threads wait for each other many times per token, so if any other program needs a core,
// using all of them can be several times slower than leaving one free.
class ThreadTuner {
 public:
  explicit ThreadTuner(int cores = 1) : cores_(std::max(1, cores)) {}
  int threads() const { return cores_ - (fewer_ ? 1 : 0); }
  // Starts a reply with the choice that reading its prompt settled on.
  void start(bool fewer) {
    if (cores_ < 2 || (fewer == fewer_ && !trying_)) return;
    fewer_ = fewer;
    trying_ = false;
    n_ = slow_ = 0;
    wait_ = 32;
    avg_[0] = avg_[1] = 0;
  }
  // Reports how long the last token took. Returns true when threads() changed.
  bool token(double seconds) {
    if (cores_ < 2 || seconds <= 0) return false;
    double &mine = avg_[fewer_], other = avg_[!fewer_];
    n_++;
    if (trying_) {
      mine += (seconds - mine) / n_;
      bool worse = seconds > other * 1.1;
      if (n_ < 3 && !worse) return false;
      trying_ = false;
      n_ = 0;
      if (mine < other * 0.95) {
        wait_ = 32;
        return false;
      }
      wait_ = std::min(512, wait_ * 4);
      fewer_ = !fewer_;
      return true;
    }
    slow_ = mine > 0 && seconds > mine * 1.5 ? slow_ + 1 : 0;
    // A lasting slowdown is worth another look at once. Otherwise compare the two only now and then.
    bool look = slow_ >= 2 || n_ >= wait_;
    mine = mine > 0 ? mine * 0.8 + seconds * 0.2 : seconds;
    if (!look) return false;
    trying_ = true;
    slow_ = n_ = 0;
    fewer_ = !fewer_;
    avg_[fewer_] = 0;
    return true;
  }

 private:
  int cores_, n_ = 0, wait_ = 8, slow_ = 0;
  bool fewer_ = false, trying_ = false;
  double avg_[2] = {0, 0};  // seconds per token with all cores, and with one fewer
};

// CPU time used so far, in seconds, by the whole computer and by this process.
struct CpuUse {
  double at = 0, all = 0, own = 0;  // at == 0 when unknown
  // Cores kept busy by other programs since `from`, or -1 when the gap is too short to tell.
  double others_since(const CpuUse &from) const {
    double gap = at - from.at;
    if (from.at <= 0 || at <= 0 || gap < 0.2) return -1;
    return std::max(0.0, ((all - from.all) - (own - from.own)) / gap);
  }
};

CpuUse cpu_use();

// Threads for a separate generation engine: `wanted`, or up to 8 that leave room for busy programs on the CPU.
int media_threads(int wanted, bool gpu);

// Threads for reading a prompt. Leaves room for other busy programs, since llama.cpp's threads stall
// whenever one of them has to wait for a core. Never drops below half of `threads`.
inline int prompt_threads(int threads, int logical, double others) {
  if (threads < 2 || others < 0.6) return threads;
  int spare = std::max(0, logical - threads);
  int give = std::max(1, (int)(others + 0.4)) - spare;
  return std::max(std::max(1, (threads + 1) / 2), threads - std::max(0, give));
}
