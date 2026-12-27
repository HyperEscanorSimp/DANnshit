#pragma once
#include "vision.h"

#include <atomic>
#include <string>
#include <thread>
#include <vector>

// Voice models installed under data_dir/voice.
std::vector<VisionModel> voice_models(const std::string &data_dir);
// Whether a voice model can listen or speak, judged by its name.
bool voice_listens(const std::string &model);
bool voice_speaks(const std::string &model);

// Records from the microphone into a WAV file until stopped, silence follows speech, or a minute passes.
// Returns "" or an error.
std::string record_audio(const std::string &out, const std::atomic<bool> &stop);
// Text cleaned up for speaking.
std::string speakable(const std::string &text);

// Plays a WAV file in the background.
class Player {
 public:
  ~Player() { stop(); }
  std::string play(const std::string &file);
  void stop();
  bool playing() const { return on_; }

 private:
  std::thread t_;
  std::atomic<int> pid_{0};
  std::atomic<bool> on_{false};
};
