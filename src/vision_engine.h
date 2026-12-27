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
  void unload();
  std::atomic<bool> cancel{false};

 private:
  struct Impl;
  std::unique_ptr<Impl> impl_;
};
