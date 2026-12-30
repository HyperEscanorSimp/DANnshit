#pragma once
#include <stdint.h>
#ifdef __cplusplus
extern "C" {
#endif

// Text-to-image for the DAN mobile app. There is no way to pass in a picture.
// Call everything except dan_image_stop from one worker thread at a time.
// Implemented in dan_image.cpp on top of stable-diffusion.cpp; compiled into libdanimg
// and reached from Java through mobile/android/jni_image.cpp.

// Called during generation with the current stage name (e.g. a step description), how
// many units are `done` out of `total`, and the caller's opaque `user` pointer. It runs
// on the worker thread and is throttled, so it is not called for every tiny change.
typedef void (*dan_image_progress_fn)(const char *stage, int done, int total, void *user);

// Fills `rgb` (size * size * 3 bytes). Returns "" on success or an error.
// model: path to the model file; prompt/negative: text prompts (negative may be null);
// size: width and height in pixels; steps: sampling steps; cfg: prompt guidance strength;
// sampler: sampling method name (null or empty = default); seed: random seed.
// `rgb` must be a caller-allocated buffer of exactly that size; pixels are row-major R,G,B.
const char *dan_image_draw(const char *model, const char *prompt, const char *negative, int size, int steps,
                           float cfg, const char *sampler, int64_t seed, unsigned char *rgb,
                           dan_image_progress_fn progress, void *user);
void dan_image_stop(void);
// Clears a stop requested before dan_image_draw started, so the next draw can run.
void dan_image_reset_stop(void);

#ifdef __cplusplus
}
#endif
