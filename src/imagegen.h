#pragma once
#include <atomic>
#include <string>
#include <vector>

extern const char *const kImageEngineUrl;
extern const char *const kImageGpuEngineUrl;
// The installed GPU image engine, or "".
std::string image_gpu_engine(const std::string &data_dir);
// The installed image engine, or "".
std::string image_engine(const std::string &data_dir);
// Checks and unpacks the downloaded engine. Returns "" or an error.
std::string install_image_engine(const std::string &data_dir, const std::string &zip, bool gpu = false);
std::vector<std::string> image_models(const std::string &data_dir);
// Generates a PNG. Returns "" or an error.
std::string generate_image(const std::string &engine, const std::string &model, const std::string &prompt,
                           const std::string &out, int threads, std::atomic<int> *pid);
// The subject of a chat message that asks for an image, or "".
std::string image_request(const std::string &text);
