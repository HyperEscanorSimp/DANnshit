#pragma once
#include <atomic>
#include <string>
#include <utility>
#include <vector>

// Progress of a running media generation, shared with the UI thread.
struct GenProgress {
  std::atomic<int> step{0}, steps{0};
  std::atomic<int> phase{0};  // 0 preparing, 1 sampling, 2 finishing
  std::atomic<long long> sample_ms{0};  // milliseconds per sampling step
  std::atomic<int> more{0};  // sampling stages still to come
  std::atomic<int> before{0};  // steps of finished sampling stages
};

// The family of a video model file: "wan", "wan5b", "a14b", "ltx", "hunyuan", or "" if unsupported.
std::string video_family(const std::string &model);
// Why a video model file cannot be used, or "".
std::string video_problem(const std::string &model);
// The high-noise half that goes with a Wan 2.2 A14B low-noise file or link, or "".
std::string video_pair(const std::string &model);
std::vector<std::string> video_models(const std::string &data_dir);
// Companion files still missing for a video model, as (url, destination).
// `source` is the link the model comes from, used to find an A14B model's other half.
std::vector<std::pair<std::string, std::string>> video_parts(const std::string &data_dir, const std::string &model,
                                                             const std::string &source = "");
// Approximate download size in MB of the companion files a video model needs.
int video_parts_mb(const std::string &model, bool missing_only = false, const std::string &data_dir = "");
// Where an A14B model's high-noise half is kept.
std::string video_pair_path(const std::string &data_dir, const std::string &model);

// The size and length of generated clips.
struct VideoClip {
  int w = 448, h = 256, secs = 2;
  bool smooth = false;  // full frame rate; otherwise half to save time on a CPU
};
// A clip size that suits this hardware.
VideoClip default_clip(int cpus, long long ram, bool gpu);
// Parses "640x384", "large", "480p" and the like into `c`.
bool parse_clip_size(const std::string &text, VideoClip &c);
// The /video arguments for a plain-text request to change the clip size or length, or "".
std::string clip_request(const std::string &text);
// The stable-diffusion.cpp arguments for a clip.
std::vector<std::string> video_args(const std::string &engine, const std::string &data_dir, const std::string &model,
                                    const std::string &prompt, const std::string &out, int threads, const VideoClip &clip);
// Generates a short video. Returns "" or an error.
std::string generate_video(const std::string &engine, const std::string &data_dir, const std::string &model,
                           const std::string &prompt, const std::string &out, int threads, std::atomic<int> *pid,
                           GenProgress &progress, const VideoClip &clip = VideoClip());
// Reads stable-diffusion.cpp progress output.
void read_progress(const std::string &chunk, std::string &pending, GenProgress &p);
// The subject of a chat message that asks for a video, or "".
std::string video_request(const std::string &text);

extern const char *const kAudioEngineUrl;
extern const char *const kAudioGpuEngineUrl;
std::string audio_engine(const std::string &data_dir, bool gpu = false);
// Checks and unpacks the downloaded audio engine. Returns "" or an error.
std::string install_audio_engine(const std::string &data_dir, const std::string &tgz, bool gpu = false);
std::vector<std::string> audio_models(const std::string &data_dir);
// "music", "sfx" or "" when a model can do either.
std::string audio_kind(const std::string &model);
// Generates a WAV file. Returns "" or an error.
std::string generate_audio(const std::string &engine, const std::string &model, const std::string &prompt, int seconds,
                           const std::string &out, int threads, bool gpu, std::atomic<int> *pid);
// The subject of a chat message that asks for a sound effect or music, or "". Sets `music`.
std::string audio_request(const std::string &text, bool &music);
