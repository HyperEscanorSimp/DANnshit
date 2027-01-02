#pragma once
#include "vision.h"

#include <atomic>
#include <condition_variable>
#include <mutex>
#include <string>
#include <thread>
#include <vector>

// Voice models installed under data_dir/voice.
std::vector<VisionModel> voice_models(const std::string &data_dir);
// Whether a voice model can listen or speak, judged by its name.
bool voice_listens(const std::string &model);
bool voice_speaks(const std::string &model);
VisionModel select_voice_model(const std::vector<VisionModel> &models, const std::string &selected,
                               const std::string &speaker, bool listen);

// Records from the microphone into a WAV file until stopped, silence follows speech, or a minute passes.
// Returns "" or an error.
// `no_speech` distinguishes an idle microphone from a recording failure.
std::string record_audio(const std::string &out, const std::atomic<bool> &stop, bool *no_speech = nullptr);
// Where to end the next piece of a long recording that starts at sample `from`. Pieces are about equal
// and at most a minute long, and each cut falls in a quiet moment.
size_t audio_cut(const float *pcm, size_t n, size_t from, int rate);
// Adds the transcript of the next piece to `text`.
void join_transcript(std::string &text, const std::string &piece);
// Text cleaned up for speaking.
std::string speakable(const std::string &text);

// Whether speech that is still being generated can start playing without running out.
// `have` is the seconds of audio ready, `spent` the seconds it took, and `expect` the likely total length.
bool speech_ready(double have, double spent, double expect);
// A generous guess at how many seconds `text` takes to say.
double speech_length(const std::string &text);

// Plays a WAV file in the background.
class Player {
 public:
  ~Player() { stop(); }
  std::string play(const std::string &file);
  void stop();
  bool playing() const { return on_; }
  // Prepares to play audio while it is generated. Returns false when this system cannot.
  bool arm();
  // Adds mono 16-bit audio. Safe to call from another thread. After stop() the audio is dropped.
  void feed(const std::string &pcm, int rate);
  // Ends the audio fed so far. Returns false when none of it could be played this way.
  bool finish();

 private:
  void stream(std::vector<std::string> cmd);
  std::mutex mu_;
  std::condition_variable cv_;
  std::string queue_;
  bool armed_ = false, fed_ = false, closed_ = false, quit_ = false, failed_ = false;
  std::thread t_;
  std::atomic<int> pid_{0};
  std::atomic<bool> on_{false};
};
