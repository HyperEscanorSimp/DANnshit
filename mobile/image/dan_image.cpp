#include "dan_image.h"

#include "stable-diffusion.h"

#include <algorithm>
#include <atomic>
#include <cstring>
#include <mutex>
#include <string>
#include <thread>

namespace {

std::mutex mu;
sd_ctx_t *active;
std::atomic<bool> stop{false};

struct Sink {
  dan_image_progress_fn fn;
  void *user;
  sd_ctx_t *ctx;
  std::string last;
  int pct = -1;
};

void on_progress(const sd_generation_progress_t *p, void *u) {
  auto *s = static_cast<Sink *>(u);
  if (stop) sd_cancel_generation(s->ctx, SD_CANCEL_ALL);
  if (!s->fn || !p->stage) return;
  int pct = p->total > 0 ? (int)(p->completed * 20 / p->total) : 0;
  if (s->last == p->stage && s->pct == pct) return;
  s->last = p->stage;
  s->pct = pct;
  s->fn(p->stage, (int)std::min<int64_t>(p->completed, 1 << 30), (int)std::min<int64_t>(p->total, 1 << 30), s->user);
}

}  // namespace

void dan_image_stop(void) {
  std::lock_guard<std::mutex> l(mu);
  stop = true;
  if (active) sd_cancel_generation(active, SD_CANCEL_ALL);
}

void dan_image_reset_stop(void) {
  stop = false;
}

const char *dan_image_draw(const char *model, const char *prompt, const char *negative, int size, int steps,
                           float cfg, const char *sampler, int64_t seed, unsigned char *rgb,
                           dan_image_progress_fn progress, void *user) {
  static bool quiet = (sd_set_log_callback([](sd_log_level_t, const char *, void *) {}, nullptr, false), true);
  (void)quiet;
  if (stop.load()) return "Stopped.";

  int hw = (int)std::thread::hardware_concurrency();
  sd_ctx_opt_t *co = sd_ctx_opt_create();
  sd_opt_set_string(co, "model_path", model);
  sd_opt_set_int(co, "n_threads", std::max(1, std::min(6, hw > 4 ? hw - 2 : hw)));
  // Release each part of the model once it has been used, to keep memory low.
  sd_opt_set_bool(co, "run_once", true);
  sd_opt_set_bool(co, "enable_mmap", true);
  sd_opt_set_bool(co, "flash_attn", true);
  sd_ctx_t *ctx = nullptr;
  sd_status_t st = sd_ctx_create(co, &ctx);
  sd_opt_free(co);
  if (st != SD_STATUS_OK || !ctx) return "Could not load the image model.";

  Sink sink{progress, user, ctx, "", -1};
  sd_ctx_set_progress_callback(ctx, on_progress, &sink, nullptr);
  // Only the model itself may be opened.
  sd_ctx_set_file_access_callback(
      ctx, [](const char *, sd_dgl_file_access_t a, void *) { return a == SD_DGL_FILE_READ_MODEL; }, nullptr);

  sd_img_gen_opt_t *o = sd_img_gen_opt_create();
  bool ok = sd_opt_set_string(o, "prompt", prompt) == SD_STATUS_OK &&
            sd_opt_set_int(o, "width", size) == SD_STATUS_OK && sd_opt_set_int(o, "height", size) == SD_STATUS_OK &&
            sd_opt_set_int(o, "seed", seed) == SD_STATUS_OK &&
            sd_opt_set_int(o, "sample.steps", steps) == SD_STATUS_OK &&
            sd_opt_set_float(o, "sample.guidance.txt_cfg", cfg) == SD_STATUS_OK;
  if (ok && negative && *negative) ok = sd_opt_set_string(o, "negative_prompt", negative) == SD_STATUS_OK;
  if (ok && sampler && *sampler) ok = sd_opt_set_string(o, "sample.method", sampler) == SD_STATUS_OK;

  sd_result_t *res = nullptr;
  {
    std::lock_guard<std::mutex> l(mu);
    active = ctx;
  }
  st = !ok ? SD_STATUS_INVALID_ARGUMENT : stop.load() ? SD_STATUS_CANCELLED : sd_generate_image(ctx, o, &res);
  bool halted;
  {
    std::lock_guard<std::mutex> l(mu);
    active = nullptr;
    halted = stop;
  }

  const char *err = "";
  if (halted || st == SD_STATUS_CANCELLED) err = "Stopped.";
  else if (st == SD_STATUS_OUT_OF_MEMORY) err = "Not enough free memory to draw that image.";
  else if (st == SD_STATUS_LOAD_FAILED) err = "Could not load the image model.";
  else if (st != SD_STATUS_OK || !res || sd_result_get_image_count(res) < 1) err = "Image generation failed.";
  else {
    const sd_tensor_t *t = sd_result_get_image(res, 0);
    int64_t c = sd_tensor_dim(t, 0);
    auto *px = static_cast<const unsigned char *>(sd_tensor_data(t));
    if (!px || c < 3 || sd_tensor_dim(t, 1) != size || sd_tensor_dim(t, 2) != size) err = "Image generation failed.";
    else
      for (int64_t i = 0; i < (int64_t)size * size; i++) memcpy(rgb + i * 3, px + i * c, 3);
  }
  if (res) sd_result_free(res);
  sd_opt_free(o);
  sd_ctx_free(ctx);
  return err;
}
