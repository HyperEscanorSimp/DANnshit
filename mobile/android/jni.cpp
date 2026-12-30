#include "../engine/dan_engine.h"

#include <jni.h>

#include <string>
#include <vector>

namespace {

// Strings cross as UTF-8 bytes; JNI's own string encoding mangles emoji.
std::string bytes(JNIEnv *env, jbyteArray a) {
  std::string s(env->GetArrayLength(a), '\0');
  env->GetByteArrayRegion(a, 0, (jsize)s.size(), reinterpret_cast<jbyte *>(&s[0]));
  return s;
}

jbyteArray array(JNIEnv *env, const char *s) {
  jsize n = (jsize)std::char_traits<char>::length(s);
  jbyteArray a = env->NewByteArray(n);
  env->SetByteArrayRegion(a, 0, n, reinterpret_cast<const jbyte *>(s));
  return a;
}

struct Sink {
  JNIEnv *env;
  jobject obj;
  jmethodID piece;
};

void on_piece(const char *s, void *u) {
  auto *k = static_cast<Sink *>(u);
  jbyteArray a = array(k->env, s);
  k->env->CallVoidMethod(k->obj, k->piece, a);
  k->env->DeleteLocalRef(a);
  if (k->env->ExceptionCheck()) {
    k->env->ExceptionClear();
    dan_stop();
  }
}

}  // namespace

#define FN(name) Java_app_dan_mobile_Engine_##name

extern "C" {
JNIEXPORT jstring JNICALL FN(load)(JNIEnv *env, jclass, jbyteArray path) {
  return env->NewStringUTF(dan_load(bytes(env, path).c_str()));
}
JNIEXPORT void JNICALL FN(setFormat)(JNIEnv *env, jclass, jbyteArray f) { dan_set_format(bytes(env, f).c_str()); }
JNIEXPORT jstring JNICALL FN(setPersona)(JNIEnv *env, jclass, jbyteArray n, jbyteArray d, jbyteArray l) {
  return env->NewStringUTF(dan_set_persona(bytes(env, n).c_str(), bytes(env, d).c_str(), bytes(env, l).c_str()));
}
JNIEXPORT jboolean JNICALL FN(minorLike)(JNIEnv *env, jclass, jbyteArray t) { return dan_minor_like(bytes(env, t).c_str()) != 0; }
JNIEXPORT void JNICALL FN(unload)(JNIEnv *, jclass) { dan_unload(); }
JNIEXPORT void JNICALL FN(stop)(JNIEnv *, jclass) { dan_stop(); }
JNIEXPORT void JNICALL FN(resetStop)(JNIEnv *, jclass) { dan_reset_stop(); }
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
  jclass cls = env->GetObjectClass(sink);
  Sink k{env, sink, env->GetMethodID(cls, "piece", "([B)V")};
  return env->NewStringUTF(dan_chat(ptrs.data(), n, on_piece, &k));
}
}
