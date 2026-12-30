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

/**
 * Finds and fetches a newer DAN APK from the fixed release location.
 *
 * <p>Flow: check() downloads the small update.txt beside the APK and parses it into an Update
 * (version code, version name, SHA-256). The UI compares the code with the installed one; if it
 * is newer, fetch() downloads DAN.apk and verifies its checksum. The caller must then confirm
 * with {@link #refuse} (package name, signing key and version code of the downloaded APK against
 * the installed app) before handing the file to Android's installer. Only https is used, and
 * only the fixed {@link #BASE} address, so the app cannot be pointed at another server.
 */
final class Update {
  /** Where the release assets live. Fixed on purpose; there is no user-supplied update URL. */
  static final String BASE = "https://github.com/HyperEscanorSimp/DANnshit/releases/download/android-1.1/";
  static final String APK = BASE + "DAN.apk";
  // Upper bound on the APK download, 100 MiB, so a bad server cannot fill the phone.
  private static final long MAX_APK = 100L << 20;

  // The release's versionCode (monotonic integer Android compares), its human versionName, and the
  // expected lowercase hex SHA-256 of DAN.apk.
  final long code;
  final String name, sha256;

  private Update(long code, String name, String sha256) {
    this.code = code;
    this.name = name;
    this.sha256 = sha256;
  }

  /**
   * Reads update.txt: one line of "versionCode versionName sha256". Every field is validated by a
   * strict pattern (digits only, short name, 64 hex characters), so malformed or hostile text is
   * rejected rather than trusted. build.sh writes this file.
   */
  static Update parse(String text) throws IOException {
    String[] p = text.trim().split(" ");
    if (p.length != 3 || !p[0].matches("[0-9]{1,9}") || !p[1].matches("[0-9A-Za-z.\\-]{1,20}")
        || !p[2].matches("[0-9a-f]{64}"))
      throw new IOException("The update information could not be read.");
    return new Update(Long.parseLong(p[0]), p[1], p[2]);
  }

  /** Downloads and parses update.txt (capped at 1 KiB). Throws if it cannot be fetched or read. */
  static Update check() throws IOException {
    ByteArrayOutputStream out = new ByteArrayOutputStream();
    get(BASE + "update.txt", out, 1024);
    return parse(new String(out.toByteArray(), StandardCharsets.US_ASCII));
  }

  /**
   * Downloads the APK to dest and checks it against {@link #sha256}. On any failure, including a
   * checksum mismatch, dest is deleted so a bad file is never left lying around to be installed.
   */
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

  /**
   * Returns why a downloaded APK is refused, or "" if it is a genuine update. The first four
   * arguments describe the installed app, the last three the downloaded file. It must be the same
   * package, signed by exactly the same non-empty set of keys (so only the original publisher can
   * update it), and have a strictly higher version code (no downgrades or reinstalling the same).
   */
  static String refuse(String pkg, long code, Set<String> signers, String newPkg, long newCode,
      Set<String> newSigners) {
    if (!pkg.equals(newPkg)) return "That download is not the DAN app.";
    // An empty signer set means the signature could not be read, which is never acceptable.
    if (signers.isEmpty() || !signers.equals(newSigners))
      return "That download is not signed with the same key as this app, so it was removed.";
    if (newCode <= code) return "That download is not newer than this app.";
    return "";
  }

  // A failure that is final and already has a message for the user. get() lets it through
  // unchanged, instead of replacing it with the generic "could not reach the server" text.
  private static final class Refused extends IOException {
    Refused(String m) {
      super(m);
    }
  }

  /**
   * Streams link into out, refusing to write more than max bytes. Redirects (GitHub release
   * downloads redirect to a CDN) are followed by hand, at most 8, and each hop must be https.
   * A declared Content-Length above max is rejected up front, the byte count is enforced while
   * reading as well, and a body shorter than its declared length counts as a cut-off connection.
   */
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
          // Enforced while reading too, because the server may not send a Content-Length.
          if (total > max) throw new Refused("The update was larger than expected.");
          out.write(buf, 0, n);
        }
      }
      // len is -1 when unknown; otherwise a mismatch means a truncated body.
      if (len >= 0 && total != len) throw new IOException("cut off");
    } catch (Refused e) {
      throw e;
    } catch (IOException e) {
      // Everything else (including the "cut off" above) is shown as a connectivity problem.
      throw new IOException("Could not reach the update server. Check your internet connection and free space.");
    } finally {
      if (c != null) c.disconnect();
    }
  }
}
