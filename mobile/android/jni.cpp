// JNI glue between the Java class app.dan.mobile.Engine and the C API of the chat engine
// (mobile/engine/dan_engine.h). It adds no logic: it converts Java arguments to C ones, calls the
// matching dan_* function and converts the result back. Built into libdan.so by mobile/engine.
#include "../engine/dan_engine.h"

#include <jni.h>

#include <string>
#include <vector>

namespace {

// Strings cross as UTF-8 bytes; JNI's own string encoding mangles emoji.
// Copies a Java byte[] into a std::string (which may contain any bytes, so it is sized first
// and filled with GetByteArrayRegion rather than treated as a C string).
std::string bytes(JNIEnv *env, jbyteArray a) {
  std::string s(env->GetArrayLength(a), '\0');
  env->GetByteArrayRegion(a, 0, (jsize)s.size(), reinterpret_cast<jbyte *>(&s[0]));
  return s;
}

// The reverse of bytes(): makes a new Java byte[] from a NUL-terminated C string, byte for byte.
jbyteArray array(JNIEnv *env, const char *s) {
  jsize n = (jsize)std::char_traits<char>::length(s);
  jbyteArray a = env->NewByteArray(n);
  env->SetByteArrayRegion(a, 0, n, reinterpret_cast<const jbyte *>(s));
  return a;
}

// Everything the streaming callback needs to call back into Java: the JNI environment of the
// thread running chat(), the Engine.Sink object and the id of its piece(byte[]) method. It lives
// on the stack of chat() and is passed to the engine as the opaque user pointer.
struct Sink {
  JNIEnv *env;
  jobject obj;
  jmethodID piece;
};

// Called by the engine for each generated fragment of text, on the same thread as dan_chat(),
// which is why using the stored JNIEnv is valid. The fragment goes to Java as bytes.
void on_piece(const char *s, void *u) {
  auto *k = static_cast<Sink *>(u);
  jbyteArray a = array(k->env, s);
  k->env->CallVoidMethod(k->obj, k->piece, a);
  // Free the local reference right away: a long reply produces thousands of fragments and the
  // JNI local reference table is small.
  k->env->DeleteLocalRef(a);
  // If the Java callback threw, an exception would stay pending and break later JNI calls.
  // Clear it and ask the engine to stop, so a failing UI does not keep a generation running.
  if (k->env->ExceptionCheck()) {
    k->env->ExceptionClear();
    dan_stop();
  }
}

}  // namespace

// Builds the exported symbol name the JVM looks up for a native method of app.dan.mobile.Engine.
#define FN(name) Java_app_dan_mobile_Engine_##name

// extern "C" so the names are not mangled; the JVM finds them by their exact C names.
extern "C" {
// Engine.load: loads the model at the given UTF-8 path. Returns "" or an error message.
JNIEXPORT jstring JNICALL FN(load)(JNIEnv *env, jclass, jbyteArray path) {
  return env->NewStringUTF(dan_load(bytes(env, path).c_str()));
}
// Engine.setFormat: selects the chat template used to build prompts.
JNIEXPORT void JNICALL FN(setFormat)(JNIEnv *env, jclass, jbyteArray f) { dan_set_format(bytes(env, f).c_str()); }
// Engine.setPersona: sets the character's name, description and look. Returns "" or an error.
JNIEXPORT jstring JNICALL FN(setPersona)(JNIEnv *env, jclass, jbyteArray n, jbyteArray d, jbyteArray l) {
  return env->NewStringUTF(dan_set_persona(bytes(env, n).c_str(), bytes(env, d).c_str(), bytes(env, l).c_str()));
}
// Engine.unload: frees the model.
JNIEXPORT void JNICALL FN(unload)(JNIEnv *, jclass) { dan_unload(); }
// Engine.stop / resetStop: set and clear the engine's stop flag. Safe to call from another
// thread while chat() runs, which is what lets the UI cancel a reply.
JNIEXPORT void JNICALL FN(stop)(JNIEnv *, jclass) { dan_stop(); }
JNIEXPORT void JNICALL FN(resetStop)(JNIEnv *, jclass) { dan_reset_stop(); }
// Engine.chat: converts the byte[][] of turns to C strings, runs the engine and streams the reply
// through on_piece. The copies in `text` keep the C strings valid for the whole call, and
// `ptrs` is the array of pointers the C API wants. Blocks until the reply is complete or stopped.
// Returns "" or an error message.
JNIEXPORT jstring JNICALL FN(chat)(JNIEnv *env, jclass, jobjectArray turns, jobject sink) {
  int n = env->GetArrayLength(turns);
  std::vector<std::string> text(n);
  std::vector<const char *> ptrs(n);
  for (int i = 0; i < n; i++) {
    auto a = (jbyteArray)env->GetObjectArrayElement(turns, i);
    text[i] = bytes(env, a);
    env->DeleteLocalRef(a);
    ptrs[i] = text[i].c_str();
  }
  // Look the callback method up once, here, rather than for every fragment.
  jclass cls = env->GetObjectClass(sink);
  Sink k{env, sink, env->GetMethodID(cls, "piece", "([B)V")};
  return env->NewStringUTF(dan_chat(ptrs.data(), n, on_piece, &k));
}
}
