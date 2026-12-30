package app.dan.mobile;

/** JNI bindings for the on-device chat engine. */
final class Engine {
  interface Sink {
    void piece(byte[] utf8);
  }

  private static boolean ready;

  static synchronized void init() {
    if (!ready) {
      System.loadLibrary("dan");
      ready = true;
    }
  }

  static native String load(byte[] path);

  static native void setFormat(byte[] format);

  static native String setPersona(byte[] name, byte[] desc, byte[] look);

  static native boolean minorLike(byte[] text);

  static native void unload();

  static native void stop();

  static native void resetStop();

  static native String chat(byte[][] turns, Sink sink);
}
