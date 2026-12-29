#pragma once
#include <algorithm>
#include <cstdint>
#include <vector>

// Guesses the next tokens of a reply from an earlier place in the chat where the same tokens appeared.
// The model checks every guess in one pass and keeps only the tokens it would have chosen itself.
class TokenGuess {
 public:
  explicit TokenGuess(int most) : most_(most), len_(std::min(most, 6)) {}

  // Fills `out` with up to `room` guesses for the tokens after `last`.
  void next(const std::vector<int32_t> &chat, int32_t last, int room, std::vector<int32_t> &out) {
    out.clear();
    int want = std::min(len_, room);
    const int n = (int)chat.size();
    if (want < 1 || n < kMatch + 1) return;
    if (wait_ > 0) {
      wait_--;
      return;
    }
    // The longest earlier match of the newest tokens, preferring the latest one.
    int best = 0, from = 0;
    for (int j = n - 1; j >= kMatch - 1; j--) {
      if (chat[j] != last || chat[j - 1] != chat[n - 1]) continue;
      int k = 2;
      while (k < 24 && j - k >= 0 && chat[j - k] == chat[n - k]) k++;
      if (k >= kMatch && k > best) {
        best = k, from = j + 1;
        if (k == 24) break;
      }
    }
    if (!best) return;
    // After a miss only a long match is tried.
    if (missed_ && best < 12) return;
    for (int i = from; i < n && (int)out.size() < want; i++) out.push_back(chat[i]);
  }

  // Reports that `kept` of `tried` guesses were right and the pass took `seconds`.
  // `single` is the usual time for one token.
  void result(int tried, int kept, double seconds, double single) {
    missed_ = kept * 2 < tried;
    if (single > 0) {
      // Time saved compared with one pass per token, in single tokens.
      double saved = (kept + 1) - seconds / single;
      gain_ = gain_ * 0.7 + saved * 0.3;
      passes_++;
      if (passes_ >= 4 && gain_ < 0) {
        wait_ = pause_;
        pause_ = std::min(pause_ * 2, 512);
        gain_ = 0;
        passes_ = 0;
        len_ = std::min(most_, 3);
        return;
      }
    }
    if (kept == tried) len_ = std::min(most_, len_ * 2);
    else len_ = std::max(std::min(most_, 3), std::min(len_, kept + 1));
  }

 private:
  static constexpr int kMatch = 8;  // shorter matches turn up in ordinary chat and rarely pay off
  int most_, len_, wait_ = 0, pause_ = 32, passes_ = 0;
  double gain_ = 0;
  bool missed_ = false;
};
