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
};

extern const char *const kVideoEncoderUrl;
// The tiny decoder a video model needs.
const char *video_decoder_url(const std::string &model);
std::vector<std::string> video_models(const std::string &data_dir);
std::string video_encoder(const std::string &data_dir);
std::string video_decoder(const std::string &data_dir, const std::string &model);
// Companion files still missing for a video model, as (url, destination).
std::vector<std::pair<std::string, std::string>> video_parts(const std::string &data_dir, const std::string &model);
// Generates a short video. Returns "" or an error.
std::string generate_video(const std::string &engine, const std::string &data_dir, const std::string &model,
                           const std::string &prompt, const std::string &out, int threads, std::atomic<int> *pid,
                           GenProgress &progress);
// Reads stable-diffusion.cpp progress output.
void read_progress(const std::string &chunk, std::string &pending, GenProgress &p);
// The subject of a chat message that asks for a video, or "".
std::string video_request(const std::string &text);
