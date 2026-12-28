#pragma once
#ifdef __cplusplus
extern "C" {
#endif

// On-device chat for the DAN mobile apps. Call everything except dan_stop
// from one worker thread at a time. Functions return "" on success or an error.

typedef void (*dan_piece_fn)(const char *utf8, void *user);

const char *dan_load(const char *path);
void dan_unload(void);
// `turns` alternate user and assistant messages and end with a user message.
const char *dan_chat(const char *const *turns, int count, dan_piece_fn piece, void *user);
void dan_stop(void);
// Clears a stop requested before dan_chat started.
void dan_reset_stop(void);

#ifdef __cplusplus
}
#endif
