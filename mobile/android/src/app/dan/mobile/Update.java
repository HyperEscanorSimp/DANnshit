package app.dan.mobile;

import java.io.ByteArrayOutputStream;
import java.io.File;
import java.io.FileOutputStream;
import java.io.IOException;
import java.io.InputStream;
import java.io.OutputStream;
import java.net.HttpURLConnection;
import java.net.URL;
import java.nio.charset.StandardCharsets;
import java.util.Set;

/** Finds and fetches a newer DAN APK from the fixed release location. */
final class Update {
  static final String BASE = "https://github.com/HyperEscanorSimp/DANnshit/releases/download/android-1.1/";
  static final String APK = BASE + "DAN.apk";
  private static final long MAX_APK = 100L << 20;

  final long code;
  final String name, sha256;

  private Update(long code, String name, String sha256) {
    this.code = code;
    this.name = name;
    this.sha256 = sha256;
  }

  /** Reads update.txt: one line of "versionCode versionName sha256". */
  static Update parse(String text) throws IOException {
    String[] p = text.trim().split(" ");
    if (p.length != 3 || !p[0].matches("[0-9]{1,9}") || !p[1].matches("[0-9A-Za-z.\\-]{1,20}")
        || !p[2].matches("[0-9a-f]{64}"))
      throw new IOException("The update information could not be read.");
    return new Update(Long.parseLong(p[0]), p[1], p[2]);
  }

  static Update check() throws IOException {
    ByteArrayOutputStream out = new ByteArrayOutputStream();
    get(BASE + "update.txt", out, 1024);
    return parse(new String(out.toByteArray(), StandardCharsets.US_ASCII));
  }

  void fetch(File dest) throws IOException {
    try {
      try (OutputStream out = new FileOutputStream(dest)) {
        get(APK, out, MAX_APK);
      }
      if (!sha256.equals(Net.sha256(dest)))
        throw new Refused("The update download did not match its checksum. Try again in a minute.");
    } catch (IOException e) {
      dest.delete();
      throw e;
    }
  }

  /** Returns why a downloaded APK is refused, or "" if it is a genuine update. */
  static String refuse(String pkg, long code, Set<String> signers, String newPkg, long newCode,
      Set<String> newSigners) {
    if (!pkg.equals(newPkg)) return "That download is not the DAN app.";
    if (signers.isEmpty() || !signers.equals(newSigners))
      return "That download is not signed with the same key as this app, so it was removed.";
    if (newCode <= code) return "That download is not newer than this app.";
    return "";
  }

  private static final class Refused extends IOException {
    Refused(String m) {
      super(m);
    }
  }

  @SuppressWarnings("deprecation")
  private static void get(String link, OutputStream out, long max) throws IOException {
    HttpURLConnection c = null;
    try {
      URL url = new URL(link);
      for (int hops = 0; ; hops++) {
        if (!"https".equals(url.getProtocol())) throw new Refused("The update link was not secure.");
        c = (HttpURLConnection) url.openConnection();
        c.setInstanceFollowRedirects(false);
        c.setUseCaches(false);
        c.setConnectTimeout(10000);
        c.setReadTimeout(20000);
        int s = c.getResponseCode();
        if (s >= 300 && s < 400 && hops < 8 && c.getHeaderField("Location") != null) {
          url = new URL(url, c.getHeaderField("Location"));
          c.disconnect();
          continue;
        }
        if (s != 200) throw new Refused("Could not get the update (HTTP " + s + ").");
        break;
      }
      long total = 0, len = c.getContentLengthLong();
      if (len > max) throw new Refused("The update was larger than expected.");
      try (InputStream in = c.getInputStream()) {
        byte[] buf = new byte[1 << 15];
        for (int n; (n = in.read(buf)) > 0; ) {
          total += n;
          if (total > max) throw new Refused("The update was larger than expected.");
          out.write(buf, 0, n);
        }
      }
      if (len >= 0 && total != len) throw new IOException("cut off");
    } catch (Refused e) {
      throw e;
    } catch (IOException e) {
      throw new IOException("Could not reach the update server. Check your internet connection and free space.");
    } finally {
      if (c != null) c.disconnect();
    }
  }
}
