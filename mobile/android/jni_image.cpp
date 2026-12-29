#include "../image/dan_image.h"

#include <jni.h>

#include <string>
#include <vector>

namespace {

std::string bytes(JNIEnv *env, jbyteArray a) {
  std::string s(env->GetArrayLength(a), '\0');
  env->GetByteArrayRegion(a, 0, (jsize)s.size(), reinterpret_cast<jbyte *>(&s[0]));
  return s;
}

struct Sink {
  JavaVM *vm;
  jobject obj;
  jmethodID progress;
};

void on_progress(const char *stage, int done, int total, void *u) {
  auto *k = static_cast<Sink *>(u);
  JNIEnv *env = nullptr;
  bool attached = false;
  if (k->vm->GetEnv(reinterpret_cast<void **>(&env), JNI_VERSION_1_6) != JNI_OK) {
#ifdef __ANDROID__
    if (k->vm->AttachCurrentThread(&env, nullptr) != JNI_OK) return;
#else
    if (k->vm->AttachCurrentThread(reinterpret_cast<void **>(&env), nullptr) != JNI_OK) return;
#endif
    attached = true;
  }
  jstring s = env->NewStringUTF(stage);
  env->CallVoidMethod(k->obj, k->progress, s, (jint)done, (jint)total);
  env->DeleteLocalRef(s);
  if (env->ExceptionCheck()) env->ExceptionClear();
  if (attached) k->vm->DetachCurrentThread();
}

}  // namespace

#define FN(name) Java_app_dan_mobile_ImageEngine_##name

extern "C" {
JNIEXPORT void JNICALL FN(stop)(JNIEnv *, jclass) { dan_image_stop(); }
JNIEXPORT void JNICALL FN(resetStop)(JNIEnv *, jclass) { dan_image_reset_stop(); }
JNIEXPORT jstring JNICALL FN(draw)(JNIEnv *env, jclass, jbyteArray model, jbyteArray prompt, jbyteArray negative,
                                   jint size, jint steps, jfloat cfg, jbyteArray sampler, jlong seed,
                                   jintArray out, jobject sink) {
  Sink k{};
  env->GetJavaVM(&k.vm);
  k.obj = env->NewGlobalRef(sink);
  k.progress = env->GetMethodID(env->GetObjectClass(sink), "progress", "(Ljava/lang/String;II)V");
  std::vector<unsigned char> rgb((size_t)size * size * 3);
  const char *err = dan_image_draw(bytes(env, model).c_str(), bytes(env, prompt).c_str(),
                                   bytes(env, negative).c_str(), size, steps, cfg, bytes(env, sampler).c_str(),
                                   seed, rgb.data(), on_progress, &k);
  env->DeleteGlobalRef(k.obj);
  if (!*err) {
    std::vector<jint> argb((size_t)size * size);
    for (size_t i = 0; i < argb.size(); i++)
      argb[i] = (jint)(0xff000000u | rgb[i * 3] << 16 | rgb[i * 3 + 1] << 8 | rgb[i * 3 + 2]);
    env->SetIntArrayRegion(out, 0, (jsize)argb.size(), argb.data());
  }
  return env->NewStringUTF(err);
}
}
