#pragma once
#include "mediagen.h"

#include <atomic>
#include <string>
#include <vector>

// Image LoRA training: a set of tagged pictures is kept in data_dir/imagetrain/<name>/images,
// one .txt caption beside each, and trained with an external copy of kohya-ss sd-scripts.

// Booru style tags ("cloud white_sky" or "cloud, white") as a "cloud, white sky" caption.
std::string booru_caption(const std::string &text);
// The caption from a picture's embedded metadata (PNG, JPEG or WebP), or "".
std::string image_tags(const std::string &path);

struct ImageImport {
  int added = 0, untagged = 0;
  std::string error;
};
// Copies the tagged pictures in a folder (or one file) into a set. Pictures without embedded tags
// may have a .txt file beside them instead. The originals are only read.
ImageImport add_images(const std::string &source, const std::string &set_dir, const std::string &trigger, const std::atomic<bool> &cancel);
int count_images(const std::string &set_dir);

struct BooruPost {
  std::string id, url, ext, caption;
};
// The JSON API address of one page (from 0) of a booru search link, or "" if the link is not https.
std::string booru_api(const std::string &link, int page);
// The usable posts of an API reply: general-rated pictures with tags. `seen` receives the number of posts listed.
std::vector<BooruPost> booru_posts(const std::string &reply, const std::string &link, int *seen = nullptr);
// Downloads up to `most` pictures and their tags from a booru search into a set.
ImageImport scrape_images(const std::string &link, const std::string &set_dir, const std::string &trigger, int most, std::atomic<int> *pid,
                          const std::atomic<bool> &cancel);

// "sd15", "sdxl" or "flux" for a trainable .safetensors checkpoint; otherwise "" and `why`.
std::string image_model_family(const std::string &model, std::string &why);

bool image_trainer_ready(const std::string &data_dir);
// Downloads the trainer and its Python packages. Returns "" or an error.
std::string install_image_trainer(const std::string &data_dir, std::atomic<int> *pid, const std::atomic<bool> &cancel);
// Trains a LoRA from a set and writes it to `out` (.safetensors). `steps` of 0 picks a number. Returns "" or an error.
std::string train_image_lora(const std::string &data_dir, const std::string &set_dir, const std::string &model, const std::string &out,
                             int steps, std::atomic<int> *pid, const std::atomic<bool> &cancel, GenProgress &progress);
// Writes a copy of `model` with the LoRA merged in, so it can draw like any other checkpoint. Returns "" or an error.
std::string merge_image_lora(const std::string &data_dir, const std::string &model, const std::string &lora, const std::string &out,
                             std::atomic<int> *pid, const std::atomic<bool> &cancel);
