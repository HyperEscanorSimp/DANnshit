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
// Chooses the prompt format for the next dan_load. "" or "auto" uses the model's own.
void dan_set_format(const char *format);
// Whether a character reads as a minor, so adult pictures of them are refused.
int dan_minor_like(const char *text);
// Sets the roleplay character for later chats. Empty strings return to DAN.
// Returns an error, and keeps the old character, if the character is not allowed.
const char *dan_set_persona(const char *name, const char *desc, const char *look);

#ifdef __cplusplus
}
#endif
