#pragma once
#include "vision.h"

#include <atomic>
#include <memory>

// Runs a vision-language model through llama.cpp's mtmd.
class VisionEngine {
 public:
  VisionEngine();
  ~VisionEngine();
  // Loads the model if needed and answers `prompt` about `img`. Returns false with `error`.
  bool ask(const std::string &model, const std::string &mmproj, const Image &img, const std::string &prompt,
           bool think, int threads, std::string &answer, std::string &error);
  // Answers `prompt` about an image or audio file.
  bool ask_file(const std::string &model, const std::string &mmproj, const std::string &file, const std::string &prompt,
                bool think, int threads, int limit, std::string &answer, std::string &error);
  void unload();
  std::atomic<bool> cancel{false};

 private:
  bool load(const std::string &model, const std::string &mmproj, int threads, std::string &error);
  bool run(void *bitmap, const std::string &prompt, bool think, int limit, std::string &answer, std::string &error);
  struct Impl;
  std::unique_ptr<Impl> impl_;
};

// Decodes an image file into RGB.
bool load_image(const std::string &path, Image &img);
