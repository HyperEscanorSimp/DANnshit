package app.dan.mobile;

import java.io.BufferedReader;
import java.io.FileReader;

/** JNI bindings for the on-device image engine. */
final class ImageEngine {
  interface Sink {
    void progress(String stage, int done, int total);
  }

  private static boolean ready;

  /** The ARM build of the engine needs the dot-product and half-float instructions. */
  static boolean supported() {
    String arch = System.getProperty("os.arch", "");
    if (!arch.contains("aarch64")) return true;
    try (BufferedReader r = new BufferedReader(new FileReader("/proc/cpuinfo"))) {
      for (String l; (l = r.readLine()) != null; ) {
        if (!l.startsWith("Features")) continue;
        String f = " " + l.substring(l.indexOf(':') + 1).trim() + " ";
        return f.contains(" asimddp ") && f.contains(" asimdhp ");
      }
    } catch (Exception ignored) {
    }
    return false;
  }

  static synchronized void init() {
    if (!ready) {
      System.loadLibrary("danimg");
      ready = true;
    }
  }

  static native void stop();

  static native void resetStop();

  static native String draw(byte[] model, byte[] prompt, byte[] negative, int size, int steps, float cfg,
      byte[] sampler, long seed, int[] out, Sink sink);
}
