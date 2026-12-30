#include "dan_image.h"

#include "stable-diffusion.h"

#include <algorithm>
#include <atomic>
#include <cstring>
#include <mutex>
#include <string>
#include <thread>

// Text-to-image engine built on stable-diffusion.cpp. Flow of dan_image_draw: create a
// model context -> configure one generation -> run it (progress reported through a
// callback, cancellable via dan_image_stop) -> copy the finished picture into the
// caller's RGB buffer -> free everything. Nothing is kept loaded between calls, which
// keeps memory use low on phones at the cost of reloading the model each time.
namespace {

std::mutex mu;          // Guards `active` so dan_image_stop never touches a freed context.
sd_ctx_t *active;       // Context of the generation in progress, or null.
std::atomic<bool> stop{false};  // Cancel request, set by dan_image_stop, cleared by reset.

// State handed to the progress callback through its opaque `user` pointer.
struct Sink {
  dan_image_progress_fn fn;  // Caller's progress callback (may be null).
  void *user;                // Caller's opaque pointer for `fn`.
  sd_ctx_t *ctx;             // Context to cancel when a stop was requested.
  std::string last;          // Last stage name reported.
  int pct = -1;              // Last progress step reported, in 5% units (0..20).
};

// Progress callback from stable-diffusion.cpp. Also the cancellation checkpoint: the
// library calls it regularly, so a stop request is turned into a real cancel here.
// Updates are throttled: forwarded only when the stage changes or progress moves by a
// 5% step, to avoid flooding the UI thread.
void on_progress(const sd_generation_progress_t *p, void *u) {
  auto *s = static_cast<Sink *>(u);
  if (stop) sd_cancel_generation(s->ctx, SD_CANCEL_ALL);
  if (!s->fn || !p->stage) return;
  int pct = p->total > 0 ? (int)(p->completed * 20 / p->total) : 0;
  if (s->last == p->stage && s->pct == pct) return;
  s->last = p->stage;
  s->pct = pct;
  // Clamp 64-bit counters into int range for the C callback.
  s->fn(p->stage, (int)std::min<int64_t>(p->completed, 1 << 30), (int)std::min<int64_t>(p->total, 1 << 30), s->user);
}

}  // namespace

// Requests cancellation. Callable from any thread: it sets the flag (which on_progress
// and dan_image_draw check) and, under the lock, also cancels a generation already running.
void dan_image_stop(void) {
  std::lock_guard<std::mutex> l(mu);
  stop = true;
  if (active) sd_cancel_generation(active, SD_CANCEL_ALL);
}

// Clears a stale stop request so the next draw is not cancelled immediately.
void dan_image_reset_stop(void) {
  stop = false;
}

// Generates one square image of `size` x `size` pixels into `rgb` (3 bytes per pixel, row
// by row). `negative` and `sampler` are optional (null or empty = library default).
// Returns "" on success, otherwise a user-facing error string.
const char *dan_image_draw(const char *model, const char *prompt, const char *negative, int size, int steps,
                           float cfg, const char *sampler, int64_t seed, unsigned char *rgb,
                           dan_image_progress_fn progress, void *user) {
  // One-time (static initialiser) switch that silences the library's log output.
  static bool quiet = (sd_set_log_callback([](sd_log_level_t, const char *, void *) {}, nullptr, false), true);
  (void)quiet;
  if (stop.load()) return "Stopped.";

  // Up to 6 threads, leaving two cores free on bigger CPUs.
  int hw = (int)std::thread::hardware_concurrency();
  sd_ctx_opt_t *co = sd_ctx_opt_create();
  sd_opt_set_string(co, "model_path", model);
  sd_opt_set_int(co, "n_threads", std::max(1, std::min(6, hw > 4 ? hw - 2 : hw)));
  // Release each part of the model once it has been used, to keep memory low.
  sd_opt_set_bool(co, "run_once", true);
  sd_opt_set_bool(co, "enable_mmap", true);   // Map the model file instead of copying it into RAM.
  sd_opt_set_bool(co, "flash_attn", true);    // Memory-efficient attention.
  sd_ctx_t *ctx = nullptr;
  sd_status_t st = sd_ctx_create(co, &ctx);
  sd_opt_free(co);  // The options are not needed once the context exists.
  if (st != SD_STATUS_OK || !ctx) return "Could not load the image model.";

  Sink sink{progress, user, ctx, "", -1};
  sd_ctx_set_progress_callback(ctx, on_progress, &sink, nullptr);
  // Only the model itself may be opened.
  // Sandboxing: the library asks this callback before each file access, and it allows only
  // reading the model file, so the engine cannot be made to touch any other file.
  sd_ctx_set_file_access_callback(
      ctx, [](const char *, sd_dgl_file_access_t a, void *) { return a == SD_DGL_FILE_READ_MODEL; }, nullptr);

  // Describe this generation. Each setter returns a status; `ok` stays true only if all
  // succeeded. Negative prompt and sampler are set only when provided.
  sd_img_gen_opt_t *o = sd_img_gen_opt_create();
  bool ok = sd_opt_set_string(o, "prompt", prompt) == SD_STATUS_OK &&
            sd_opt_set_int(o, "width", size) == SD_STATUS_OK && sd_opt_set_int(o, "height", size) == SD_STATUS_OK &&
            sd_opt_set_int(o, "seed", seed) == SD_STATUS_OK &&
            sd_opt_set_int(o, "sample.steps", steps) == SD_STATUS_OK &&
            sd_opt_set_float(o, "sample.guidance.txt_cfg", cfg) == SD_STATUS_OK;
  if (ok && negative && *negative) ok = sd_opt_set_string(o, "negative_prompt", negative) == SD_STATUS_OK;
  if (ok && sampler && *sampler) ok = sd_opt_set_string(o, "sample.method", sampler) == SD_STATUS_OK;

  sd_result_t *res = nullptr;
  // Publish the context so dan_image_stop can cancel it. The stop flag is re-checked
  // after publishing, so a stop that arrived just before is not lost.
  {
    std::lock_guard<std::mutex> l(mu);
    active = ctx;
  }
  st = !ok ? SD_STATUS_INVALID_ARGUMENT : stop.load() ? SD_STATUS_CANCELLED : sd_generate_image(ctx, o, &res);
  // Unpublish before freeing the context below, and record whether a stop happened.
  bool halted;
  {
    std::lock_guard<std::mutex> l(mu);
    active = nullptr;
    halted = stop;
  }

  // Map the outcome to a user-facing message; a stop takes priority over other errors.
  const char *err = "";
  if (halted || st == SD_STATUS_CANCELLED) err = "Stopped.";
  else if (st == SD_STATUS_OUT_OF_MEMORY) err = "Not enough free memory to draw that image.";
  else if (st == SD_STATUS_LOAD_FAILED) err = "Could not load the image model.";
  else if (st != SD_STATUS_OK || !res || sd_result_get_image_count(res) < 1) err = "Image generation failed.";
  else {
    // Validate the result before copying: tensor dim 0 is the channel count (at least
    // RGB) and dims 1 and 2 must equal the requested size, so the copy cannot overrun `rgb`.
    const sd_tensor_t *t = sd_result_get_image(res, 0);
    int64_t c = sd_tensor_dim(t, 0);
    auto *px = static_cast<const unsigned char *>(sd_tensor_data(t));
    if (!px || c < 3 || sd_tensor_dim(t, 1) != size || sd_tensor_dim(t, 2) != size) err = "Image generation failed.";
    else
      // Pixels have `c` channels (3, or 4 with alpha); keep only the first three of each.
      for (int64_t i = 0; i < (int64_t)size * size; i++) memcpy(rgb + i * 3, px + i * c, 3);
  }
  if (res) sd_result_free(res);
  sd_opt_free(o);
  sd_ctx_free(ctx);
  return err;
}
