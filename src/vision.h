#pragma once
#include <string>
#include <vector>

// An RGB image.
struct Image {
  int w = 0, h = 0;
  std::vector<unsigned char> rgb;
};

// How a family of vision models is asked for a point on screen and how it answers.
struct VisionType {
  std::string name, match, prompt;
  std::string coords = "1000";  // "1000", "1" or "pixels"
  bool think = false;
  bool custom = false;
};

struct VisionModel {
  std::string path, mmproj;
};

// Vision models and types known to the app.
struct Vision {
  std::string config_dir, data_dir;
  std::string model, mmproj;  // the vision model in use
  std::string type;           // chosen type, or "" to pick by file name
  std::vector<VisionType> types;

  void load(const std::string &config, const std::string &data);
  void save() const;
  std::string dir() const;
  std::vector<VisionModel> list() const;
  const VisionType &current_type() const;
  const VisionType *find_type(const std::string &name) const;
  // Checks a new type. Returns "" or an error.
  std::string check_type(VisionType &t) const;
  void add_type(const VisionType &t);
  bool remove_type(const std::string &name);
};

extern const char *const kVisionModelUrl;
extern const char *const kVisionProjUrl;

// Fills in the prompt for finding `target`.
std::string vision_prompt(const VisionType &t, const std::string &target, int w, int h);
// Reads a point from a model's answer as fractions of the image. Returns false if none was found.
bool parse_point(const std::string &answer, const VisionType &t, int w, int h, double &x, double &y);
// Scales an image down so its longer side is at most `side`.
Image shrink(const Image &img, int side);
bool is_mmproj(const std::string &path);
// Whether a chat message is about clicking on screen or about vision models.
bool asks_click(const std::string &text);
bool asks_vision(const std::string &text);
// Requests to inspect the current screen, not general questions about screenshots.
bool asks_screen(const std::string &text);
