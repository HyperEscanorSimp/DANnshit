package app.dan.mobile;

import java.io.BufferedReader;
import java.io.FileReader;

/**
 * JNI bindings for the on-device image engine.
 *
 * <p>Mirrors {@link Engine} but for image generation: native methods are implemented in
 * mobile/android/jni_image.cpp, inside libdanimg.so (built from mobile/image with
 * stable-diffusion.cpp). Prompts are prepared by {@link Images} first; the model file is fetched
 * by Net. Like Engine, strings cross as UTF-8 byte arrays and a returned String is "" on success
 * or an error message.
 */
final class ImageEngine {
  /** Receives progress while a picture is drawn. Called from a native worker thread. */
  interface Sink {
    /** The current stage name, how many steps are done, and the total (as reported natively). */
    void progress(String stage, int done, int total);
  }

  // Whether libdanimg.so has been loaded yet. Guarded by the class monitor.
  private static boolean ready;

  /**
   * The ARM build of the engine needs the dot-product and half-float instructions. They are
   * compiled in (see -DGGML_CPU_ARM_ARCH in build.sh), so a CPU without them would crash with an
   * illegal instruction; this check lets the UI refuse politely instead.
   */
  static boolean supported() {
    String arch = System.getProperty("os.arch", "");
    // Not 64-bit ARM (for example a desktop JVM running the tests): the ARM extensions do not
    // apply, so there is nothing to check.
    if (!arch.contains("aarch64")) return true;
    try (BufferedReader r = new BufferedReader(new FileReader("/proc/cpuinfo"))) {
      for (String l; (l = r.readLine()) != null; ) {
        if (!l.startsWith("Features")) continue;
        // Pad with spaces so " asimddp " matches only the whole flag, not part of another one.
        String f = " " + l.substring(l.indexOf(':') + 1).trim() + " ";
        // asimddp is the dot-product extension and asimdhp is half-precision arithmetic.
        return f.contains(" asimddp ") && f.contains(" asimdhp ");
      }
    } catch (Exception ignored) {
      // If cpuinfo cannot be read we fall through and report "unsupported" to stay safe.
    }
    return false;
  }

  /** Loads libdanimg.so once; later calls do nothing. Safe from several threads. */
  static synchronized void init() {
    if (!ready) {
      System.loadLibrary("danimg");
      ready = true;
    }
  }

  /** Asks a running draw() to stop. Callable from any thread. */
  static native void stop();

  /** Clears the stop request so the next draw() is not cancelled immediately. */
  static native void resetStop();

  /**
   * Draws one square picture. model is the UTF-8 path of the model file, prompt and negative are
   * UTF-8 text, size is the width and height in pixels, steps and cfg are the diffusion step count
   * and guidance scale, sampler is a UTF-8 sampler name (empty for the default) and seed makes the
   * result repeatable. On success the pixels are written into out as size*size ARGB ints (so out
   * must have at least that length) and "" is returned; otherwise out is untouched and an error
   * message is returned. Blocks until done, so call it from a worker thread.
   */
  static native String draw(byte[] model, byte[] prompt, byte[] negative, int size, int steps, float cfg,
      byte[] sampler, long seed, int[] out, Sink sink);
}
