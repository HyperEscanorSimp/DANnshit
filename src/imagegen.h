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
// True when the engine can run with little free memory (it reads the model from disk as needed).
bool image_low_memory(const std::string &engine);

std::string generate_image(const std::string &engine, const std::string &model, const std::string &prompt,
                           const std::string &out, int threads, std::atomic<int> *pid);
// The subject of a chat message that asks for an image, or "".
std::string image_request(const std::string &text);

// ---------- Pictures a character sends in a chat-only chat ----------

// Lowers the priority of the calling thread, so a program it starts yields to the chat.
void lower_priority();
// Holds a drawing process still while the chat model answers, or lets it go on.
void hold_process(int pid, bool hold);
// The system prompt text that lets the model choose when to send a picture.
extern const char *const kScenePrompt;
// The same choice added to one message, for older models that overlook it in the system prompt.
extern const char *const kSceneOffer;
// Removes picture tags such as "[Picture: ...]" from `text` and returns the first description, or "".
std::string take_scene_tag(std::string &text, bool streaming = false);
// The subject of a roleplay action such as "*sends you a photo of the lake*", or "".
std::string scene_action(const std::string &text);
// Whether a message asks the character for a picture.
bool asks_for_scene(const std::string &text);
// The subject named in such a request, or "" when none is named or `reply` declines.
std::string asked_scene(const std::string &text, const std::string &reply);
// Whether an unasked picture fits: the reply describes enough and the picture shares something with the exchange.
bool fits_scene(const std::string &scene, const std::string &ask, const std::string &reply);
// Whether a picture must not be drawn because it could sexualize a minor.
// `who` describes the people in the chat, `recent` is the latest exchange and `older` the chat before it.
bool unsafe_scene(const std::string &scene, const std::string &who, const std::string &recent, const std::string &older = "");
// The history text for a picture, and its parts. `file` is "" for any other text.
std::string scene_record(const std::string &file, const std::string &scene);
std::string scene_file(const std::string &record, std::string *scene = nullptr);
