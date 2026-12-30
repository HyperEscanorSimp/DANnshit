package app.dan.mobile;

/**
 * JNI bindings for the on-device chat engine.
 *
 * <p>This class is a thin Java face over the native library libdan.so, which is built from
 * mobile/engine (llama.cpp underneath) and bridged by mobile/android/jni.cpp. Every native method
 * below has a matching C function named Java_app_dan_mobile_Engine_NAME in jni.cpp, which simply
 * forwards to the dan_* C API declared in mobile/engine/dan_engine.h. No logic lives here.
 *
 * <p>Text always crosses the boundary as UTF-8 byte arrays rather than java.lang.String, because
 * JNI's own string encoding (modified UTF-8) mangles characters outside the Basic Multilingual
 * Plane such as emoji. Methods that return a String return an empty string on success or a
 * human-readable error message on failure, mirroring the C API.
 *
 * <p>Threading: chat() blocks until the reply is finished, so callers run it on a worker thread.
 * stop() is the only call meant to be made from another thread while chat() is running.
 */
final class Engine {
  /**
   * Receives the reply as it is generated. The native side calls piece() once per decoded token
   * fragment, on the same thread that called chat(), so the UI layer is responsible for
   * hopping to the main thread itself.
   */
  interface Sink {
    /** A fragment of the reply as raw UTF-8 bytes (a fragment may end mid-character). */
    void piece(byte[] utf8);
  }

  // Whether libdan.so has been loaded into this process yet. Guarded by the class monitor.
  private static boolean ready;

  /**
   * Loads libdan.so once. Safe to call repeatedly and from several threads; later calls do
   * nothing. It is separate from a static initializer so that a failure to load (for example an
   * unsupported CPU) surfaces where the caller can catch it and show a message.
   */
  static synchronized void init() {
    if (!ready) {
      System.loadLibrary("dan");
      ready = true;
    }
  }

  /** Loads the GGUF model at the given UTF-8 file path. Returns "" on success, else an error. */
  static native String load(byte[] path);

  /** Sets the chat template / prompt format the model expects, as a UTF-8 format name. */
  static native void setFormat(byte[] format);

  /**
   * Sets the character the model plays: its name, a description of personality, and its visual
   * look (all UTF-8). Returns "" on success, else an error message.
   */
  static native String setPersona(byte[] name, byte[] desc, byte[] look);

  /** Frees the loaded model and its memory. Called before loading a different model. */
  static native void unload();

  /** Asks a running chat() to stop at the next token. Callable from any thread. */
  static native void stop();

  /** Clears the stop request so the next chat() is not cancelled immediately. */
  static native void resetStop();

  /**
   * Generates a reply to the conversation. Each element of turns is one UTF-8 message and the
   * messages are passed oldest first. Fragments are streamed to sink while it runs. Returns ""
   * on success, or an error message. If sink throws, the native side clears the exception and
   * stops generation.
   */
  static native String chat(byte[][] turns, Sink sink);
}
