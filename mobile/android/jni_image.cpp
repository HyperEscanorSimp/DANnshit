// JNI glue between the Java class app.dan.mobile.ImageEngine and the C API of the image engine
// (mobile/image/dan_image.h, stable-diffusion.cpp underneath). It adds no logic: it converts
// arguments, calls dan_image_* and converts the pixels and the error text back. Built into
// libdanimg.so by mobile/image.
#include "../image/dan_image.h"

#include <jni.h>

#include <string>
#include <vector>

namespace {

// Copies a Java byte[] (UTF-8 text) into a std::string. Same helper as in jni.cpp; the two
// libraries are built separately, so it is repeated here.
std::string bytes(JNIEnv *env, jbyteArray a) {
  std::string s(env->GetArrayLength(a), '\0');
  env->GetByteArrayRegion(a, 0, (jsize)s.size(), reinterpret_cast<jbyte *>(&s[0]));
  return s;
}

// What the progress callback needs to reach the Java ImageEngine.Sink. Unlike jni.cpp it stores
// the JavaVM, not a JNIEnv, because the native engine may report progress from its own worker
// threads, and a JNIEnv is only valid on the thread it was obtained on. obj must therefore be a
// global reference (a local one is also tied to the creating thread).
struct Sink {
  JavaVM *vm;
  jobject obj;
  jmethodID progress;
};

// Called by the engine as drawing advances. It may run on a thread the JVM does not know about,
// so it first looks for an existing JNIEnv and attaches the thread only if there is none,
// remembering to detach again afterwards so no thread is left attached.
void on_progress(const char *stage, int done, int total, void *u) {
  auto *k = static_cast<Sink *>(u);
  JNIEnv *env = nullptr;
  bool attached = false;
  if (k->vm->GetEnv(reinterpret_cast<void **>(&env), JNI_VERSION_1_6) != JNI_OK) {
    // The Android and desktop JNI headers declare AttachCurrentThread with different
    // parameter types, hence two spellings of the same call.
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
  // A throwing Java callback must not leave an exception pending; progress reports are not worth
  // failing the whole drawing over, so it is cleared and ignored.
  if (env->ExceptionCheck()) env->ExceptionClear();
  if (attached) k->vm->DetachCurrentThread();
}

}  // namespace

// Builds the exported symbol name the JVM looks up for a native method of app.dan.mobile.ImageEngine.
#define FN(name) Java_app_dan_mobile_ImageEngine_##name

// extern "C" so the names are not mangled; the JVM finds them by their exact C names.
extern "C" {
// ImageEngine.stop / resetStop: set and clear the engine's stop flag, callable from any thread.
JNIEXPORT void JNICALL FN(stop)(JNIEnv *, jclass) { dan_image_stop(); }
JNIEXPORT void JNICALL FN(resetStop)(JNIEnv *, jclass) { dan_image_reset_stop(); }
// ImageEngine.draw: renders one size x size picture. Data flow: Java byte[] arguments become C
// strings; the engine writes 8-bit RGB into `rgb`; on success each pixel is packed into the
// ARGB int Android's Bitmap expects (alpha forced to 0xff) and copied into the Java int[] `out`.
// The return value is the engine's error text, "" meaning success.
JNIEXPORT jstring JNICALL FN(draw)(JNIEnv *env, jclass, jbyteArray model, jbyteArray prompt, jbyteArray negative,
                                   jint size, jint steps, jfloat cfg, jbyteArray sampler, jlong seed,
                                   jintArray out, jobject sink) {
  Sink k{};
  env->GetJavaVM(&k.vm);
  // A global reference, since the callback may run on another thread.
  k.obj = env->NewGlobalRef(sink);
  k.progress = env->GetMethodID(env->GetObjectClass(sink), "progress", "(Ljava/lang/String;II)V");
  // Three bytes (R, G, B) per pixel.
  std::vector<unsigned char> rgb((size_t)size * size * 3);
  const char *err = dan_image_draw(bytes(env, model).c_str(), bytes(env, prompt).c_str(),
                                   bytes(env, negative).c_str(), size, steps, cfg, bytes(env, sampler).c_str(),
                                   seed, rgb.data(), on_progress, &k);
  // Drawing is over, so no further callbacks can arrive; release the global reference.
  env->DeleteGlobalRef(k.obj);
  // The pixels are only valid, and `out` is only written, when the engine reported no error.
  if (!*err) {
    std::vector<jint> argb((size_t)size * size);
    // Pack R, G, B bytes into 0xAARRGGBB with opaque alpha.
    for (size_t i = 0; i < argb.size(); i++)
      argb[i] = (jint)(0xff000000u | rgb[i * 3] << 16 | rgb[i * 3 + 1] << 8 | rgb[i * 3 + 2]);
    env->SetIntArrayRegion(out, 0, (jsize)argb.size(), argb.data());
  }
  return env->NewStringUTF(err);
}
}
