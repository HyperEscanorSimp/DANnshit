#pragma once
#include "vision.h"

#include <atomic>
#include <functional>
#include <memory>
#include <thread>

// Runs a vision-language model through llama.cpp's mtmd.
class VisionEngine {
 public:
  VisionEngine();
  ~VisionEngine();
  // Loads the model if needed and answers `prompt` about `img`. Returns false with `error`.
  bool ask(const std::string &model, const std::string &mmproj, const Image &img, const std::string &prompt,
           bool think, int threads, std::string &answer, std::string &error, int limit = 0);
  // Answers `prompt` about an image or audio file.
  bool ask_file(const std::string &model, const std::string &mmproj, const std::string &file, const std::string &prompt,
                bool think, int threads, int limit, std::string &answer, std::string &error);
  // Transcribes speech. `keep_loaded` retains the model and its file pages for the next utterance.
  bool listen(const std::string &model, const std::string &mmproj, const std::string &file, int threads, std::string &text,
              std::string &error, bool keep_loaded = false);
  // Speaks `text` into a WAV file. With `live`, a model that can stream also hands over the same mono 16-bit
  // audio while it is generated, starting once playback will not run out. `keep_loaded` avoids unloading between clips.
  bool speak(const std::string &model, const std::string &mmproj, const std::string &text, const std::string &voice,
             const std::string &out, int threads, std::string &error,
             const std::function<void(const std::string &, int)> &live = nullptr, bool keep_loaded = false);
  // Starts loading the model in the background ahead of use. With an image `file`, also reads that image
  // so a later ask_file about it only has to read the question.
  void preload(const std::string &model, const std::string &mmproj, int threads, const std::string &file = "",
               const std::string &prompt = "", bool think = false);
  // Abandons reading an image ahead of use, without waiting.
  void drop_ahead() { drop_ = true; }
  // Frees the model this engine last used.
  void unload();
  std::atomic<bool> cancel{false};
  struct Impl;

 private:
  bool load(const std::string &model, const std::string &mmproj, int threads, std::string &error);
  bool run(void *bitmap, const std::string &prompt, bool think, int limit, std::string &answer, std::string &error,
           const std::string &system = "You are a helpful assistant.", bool ahead = false);
  bool load_now(const std::string &model, const std::string &mmproj, int threads, std::string &error);
  void settle();
  void free_now();
  void park();
  std::thread pre_;
  std::atomic<bool> pre_busy_{false}, drop_{false};
  std::string ahead_;  // image being read ahead of use
  std::unique_ptr<Impl> impl_;
  std::string last_model_, last_proj_;
};

// Add-on models that are not in use wait in a shared pool, so either engine can reuse them.
// Frees pooled models that have been idle too long or that memory is needed for.
void trim_addons(bool all = false);
// Keeps a recent measure of how busy other programs are. Call about once a second.
void watch_cpu();
// Frees every pooled add-on model.
void clear_addons();

// Decodes an image file into RGB.
bool load_image(const std::string &path, Image &img);
// Frees idle add-on models before image, video, audio or training work unless memory is plentiful.
void room_for_media();
