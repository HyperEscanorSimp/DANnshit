#pragma once
#include <stdint.h>
#ifdef __cplusplus
extern "C" {
#endif

// Text-to-image for the DAN mobile app. There is no way to pass in a picture.
// Call everything except dan_image_stop from one worker thread at a time.

typedef void (*dan_image_progress_fn)(const char *stage, int done, int total, void *user);

// Fills `rgb` (size * size * 3 bytes). Returns "" on success or an error.
const char *dan_image_draw(const char *model, const char *prompt, const char *negative, int size, int steps,
                           float cfg, const char *sampler, int64_t seed, unsigned char *rgb,
                           dan_image_progress_fn progress, void *user);
void dan_image_stop(void);
void dan_image_reset_stop(void);

#ifdef __cplusplus
}
#endif
