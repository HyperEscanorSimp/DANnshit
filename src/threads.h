#pragma once
#include <algorithm>

// Picks between all CPU cores and one fewer while a reply is generated.
// llama.cpp's threads wait for each other many times per token, so if any other program needs a core,
// using all of them can be several times slower than leaving one free.
class ThreadTuner {
 public:
  explicit ThreadTuner(int cores = 1) : cores_(std::max(1, cores)) {}
  int threads() const { return cores_ - (fewer_ ? 1 : 0); }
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
