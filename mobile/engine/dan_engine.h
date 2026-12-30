#pragma once
// Public C API of the on-device chat engine (implemented in dan_engine.cpp). It is plain C
// so it can be called from JNI on Android (mobile/android/jni.cpp) and from Swift on iOS.
#ifdef __cplusplus
extern "C" {
#endif

// On-device chat for the DAN mobile apps. Call everything except dan_stop
// from one worker thread at a time. Functions return "" on success or an error.
// Returned strings are static and owned by the engine; callers must not free them.

// Receives each chunk of generated text (UTF-8, always whole characters) as it streams.
// `user` is the opaque pointer given to dan_chat.
typedef void (*dan_piece_fn)(const char *utf8, void *user);

// Loads a GGUF model file, replacing any loaded one. Also detects the prompt format.
const char *dan_load(const char *path);
// Frees the model and its memory. Safe to call when nothing is loaded.
void dan_unload(void);
// `turns` alternate user and assistant messages and end with a user message.
// Blocks until the reply is complete, streaming it through `piece`.
const char *dan_chat(const char *const *turns, int count, dan_piece_fn piece, void *user);
// Asks a running dan_chat to end early. The only call that may come from another thread.
void dan_stop(void);
// Clears a stop requested before dan_chat started.
void dan_reset_stop(void);
// Chooses the prompt format for the next dan_load. "" or "auto" uses the model's own.
void dan_set_format(const char *format);
// Sets the roleplay character for later chats. Empty strings return to DAN.
// Returns an error, and keeps the old character, if the character is not allowed.
const char *dan_set_persona(const char *name, const char *desc, const char *look);

#ifdef __cplusplus
}
#endif
