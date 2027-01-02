#pragma once
#include "chat.h"
#include "guess.h"
#include "store.h"
#include "threads.h"

#include <atomic>
#include <condition_variable>
#include <memory>
#include <mutex>
#include <string>
#include <thread>
#include <vector>

struct llama_model;
// The prompt format for a model without a chat template, or "" when it has its own.
std::string format_for(const struct llama_model *model, const std::string &path);

// Threads for running a model: `wanted`, or one per physical core up to 8 when it is 0.
int model_threads(int wanted);

// Whether to copy this model's weights into llama.cpp's repacked layout when it runs on the CPU.
bool repack_weights(const std::string &path);

// Drops file pages of a loaded model that the faster weight layout no longer needs.
void release_mapped_pages(const std::string &path);

enum class LlmState { Empty, Loading, Ready, Busy };

struct LlmEvent {
  enum Kind { Loaded, Failed, Piece, Done } kind;
  std::string text;
};

class Llm {
 public:
  explicit Llm(const Config &cfg);
  ~Llm();
  void load(const std::string &path, const std::string &format = "auto");
  void unload_model();
  // `budget` overrides reply tokens; `unloop` discourages repeated lines; `direct` skips reasoning for this request.
  void generate(const std::string &system, const std::vector<Message> &history, bool tools = false, int budget = 0,
                int chat_tools = 0, bool unloop = false, bool direct = false);
  // Prefills the system prompt and any earlier turns in the background so the next reply starts sooner.
  void warm(const std::string &system, bool tools, const std::vector<Message> &history = {}, bool direct = false);
  // Stops a background warmup so other work gets the CPU.
  void stop_warm();
  void stop() { cancel_ = true; }
  // Readable when a reply event is waiting, so the window can stop without waiting for the next frame.
  int wake_fd() const { return wake_r_; }
  // Keeps the prepared prompt in `file` between runs. Call before loading a model.
  void keep_prompt(const std::string &file) { keep_file_ = file; }
  // Forgets the kept prompt, for when chats or memories are deleted.
  void drop_prompt();
  LlmState state() const { return state_; }
  std::vector<LlmEvent> poll();
  // Estimated seconds left in the current reply, 0 once the estimate has run out, or -1 if unknown.
  int eta() const;
  // True if the last reply stopped at its token limit.
  bool truncated() const { return truncated_; }
  // First history turn kept in the last prompt.
  size_t kept_from() const { return window_; }
  // Whether the loaded model runs on the GPU.
  bool on_gpu() const { return on_gpu_; }
  // A message about the GPU chosen while loading, or "".
  std::string take_gpu_note();
  // True once after inference failed on the GPU.
  bool take_gpu_failure() { return gpu_failure_.exchange(false); }

 private:
  void run();
  void do_load(const std::string &path, const std::string &format);
  void do_generate(const std::string &system, const std::vector<Message> &history, bool tools, int reply_budget,
                   int chat_tools, bool direct);
  void do_warm(const std::string &system, bool tools, std::vector<Message> history, bool direct);
  bool warming_ = false;
  void unload();
  void emit(LlmEvent::Kind k, std::string t = "");
  bool decode(const int32_t *toks, int n, int pos);
  // Decodes `toks` in one pass and keeps the output of each.
  bool decode_each(const int32_t *toks, int n, int pos);
  int guess_max_ = 0;     // most guessed tokens checked in one pass
  double single_ = 0;     // usual seconds for one token

  Config cfg_;
  std::mutex mu_;
  std::condition_variable cv_;
  std::vector<LlmEvent> events_;
  std::string pending_load_, pending_format_, pending_system_;
  std::vector<Message> pending_history_;
  bool has_warm_ = false, has_gen_ = false, quit_ = false, pending_tools_ = false, pending_unload_ = false;
  std::atomic<bool> cancel_{false}, finish_step_{false};
  std::atomic<bool> warm_stop_{false};
  int wake_r_ = -1, wake_w_ = -1;
  std::atomic<LlmState> state_{LlmState::Empty};
  std::atomic<double> eta_end_{-1};  // when the current reply should finish, or -1
  std::atomic<bool> truncated_{false}, on_gpu_{false}, gpu_failure_{false};
  std::string gpu_note_, loaded_path_;
  int pending_budget_ = 0;
  int pending_chat_tools_ = 0;
  bool pending_unloop_ = false, unloop_ = false;
  bool pending_direct_ = false;
  void make_sampler();
  double prompt_rate_ = 0, gen_rate_ = 0;  // tokens per second
  double typical_ = 0;                     // usual reply length in tokens
  int prompt_left_ = 0;
  void update_eta(int done, int limit);
  ThreadTuner tuner_;
  int cores_ = 0;          // threads for prompts on the CPU, or 0 when fixed
  CpuUse use_;             // when other programs' CPU use was last measured from
  double others_ = 0, others_at_ = 0;
  void note_use(const CpuUse &from, const CpuUse &to);
  std::thread thread_;

  struct llama_model *model_ = nullptr;
  struct llama_context *ctx_ = nullptr;
  struct llama_sampler *smpl_ = nullptr;
  struct llama_batch_ext *batch_ = nullptr;
  std::unique_ptr<ChatTemplate> chat_;
  std::vector<int32_t> cached_;
  // Hybrid models cannot drop part of their cache, so keep a checkpoint of the last prompt.
  bool hybrid_ = false;
  bool repacked_ = false;  // weights were copied into a faster layout, so the file pages are spare
  struct Snap {
    std::vector<int32_t> toks;
    std::vector<uint8_t> data;
  };
  Snap base_, snap_, other_;  // system prompt prefix, latest prompt, and the previous conversation
  std::vector<Snap> older_;   // checkpoints of a few more conversations, oldest first
  Snap turn_;                 // start of the request whose tool calls are under way
  Snap roll_;                 // latest finished prompt tokens, restored when Esc stops a hybrid model
  void checkpoint(Snap &s);
  bool rewind(size_t n);
  std::string keep_file_, keep_id_;
  std::vector<int32_t> kept_;  // tokens of the prompt kept on disk
  bool keep_read_ = false;
  std::atomic<int> drops_{0};
  int warm_drops_ = 0;
  bool warmed_ = false, fresh_ = true;
  std::mutex keep_mu_;
  void read_kept();
  void write_kept();
  size_t window_ = 0;  // first history turn kept in the prompt
  std::string window_text_;
  // Last rendered prompt, so the next turn can retokenize only the changed tail.
  std::vector<PromptPart> prompt_parts_;
  std::vector<int32_t> prompt_toks_;
  std::vector<size_t> prompt_end_;  // token index just after each part
  // Tokenized prompt of the chat opened before this one.
  std::vector<PromptPart> left_parts_;
  std::vector<int32_t> left_toks_;
  std::vector<size_t> left_end_;
  std::vector<int32_t> head_toks_;
  size_t head_n_ = 0;
  std::string head_key_;
};
