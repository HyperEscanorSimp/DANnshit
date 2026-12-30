package app.dan.mobile;

import java.io.ByteArrayOutputStream;
import java.io.File;
import java.io.FileOutputStream;
import java.io.IOException;
import java.io.InputStream;
import java.io.OutputStream;
import java.net.HttpURLConnection;
import java.net.URI;
import java.net.URL;
import java.nio.charset.StandardCharsets;
import java.util.Locale;

/**
 * Network access for the DAN app.
 *
 * <p>Two jobs, both on plain java.net so they can be tested on a desktop JVM (NetTest):
 * <ul>
 *   <li>Talking to the DAN desktop app over Tailscale (or localhost): {@link #allowed},
 *       {@link #knownPath} and {@link #request}. Only a small fixed set of API paths is ever
 *       called and cleartext HTTP is restricted to private Tailscale/loopback addresses.</li>
 *   <li>Downloading a GGUF model file: {@link #download}, which is resumable, checks that the
 *       file really is GGUF, enforces a size cap and can verify a SHA-256 digest.</li>
 * </ul>
 * Instance state exists only for downloads, so one Net object can be cancelled from the UI thread
 * while another thread is inside download().
 */
final class Net {
  /** Largest model file accepted, 4 GiB. Also feeds Hub.memoryLimit. */
  static final long MAX_MODEL = 4L << 30;

  /** Download progress callback. total is -1 when unknown; (-1, -1) means "retrying". */
  interface Progress {
    void update(long done, long total);
  }

  /** An HTTP answer: the status code and the body decoded as UTF-8 text. */
  static final class Reply {
    final int status;
    final String body;

    Reply(int status, String body) {
      this.status = status;
      this.body = body;
    }
  }

  // Set by cancelDownload() from another thread and polled by the download loops.
  private volatile boolean cancelled;
  // The connection currently downloading, so cancelDownload() can close it and unblock a read.
  private volatile HttpURLConnection downloading;

  /**
   * Plain HTTP is allowed only over Tailscale or this device; anything else needs HTTPS.
   * base must be exactly scheme://host[:port] with no user info, path, query or fragment, which
   * stops tricks like "http://100.64.0.1@evil.example". Accepted cleartext hosts: localhost,
   * 127.0.0.1, *.ts.net MagicDNS names, Tailscale's CGNAT range 100.64.0.0/10, and a bare
   * MagicDNS machine name. Traffic to those is already encrypted by Tailscale or never leaves
   * the phone.
   */
  static boolean allowed(String base) {
    try {
      URI u = new URI(base);
      String scheme = u.getScheme(), host = u.getHost();
      // Reject anything but a bare origin.
      if (scheme == null || host == null || u.getRawUserInfo() != null || u.getRawQuery() != null
          || u.getRawFragment() != null || !(u.getRawPath() == null || u.getRawPath().isEmpty())) return false;
      if (scheme.equals("https")) return true;
      if (!scheme.equals("http")) return false;
      host = host.toLowerCase(Locale.ROOT);
      if (host.equals("localhost") || host.equals("127.0.0.1") || host.endsWith(".ts.net")) return true;
      if (host.matches("[0-9]+\\.[0-9]+\\.[0-9]+\\.[0-9]+")) {
        String[] p = host.split("\\.");
        // Length check first keeps parseInt from overflowing on absurdly long digit strings.
        for (String s : p) if (s.length() > 3 || Integer.parseInt(s) > 255) return false;
        int a = Integer.parseInt(p[0]), b = Integer.parseInt(p[1]);
        // 100.64.0.0/10 is the range Tailscale assigns to devices.
        return a == 100 && b >= 64 && b <= 127;
      }
      // A bare MagicDNS machine name. All-digit names and 0x... are excluded because some
      // resolvers read those as numeric IP addresses, which would bypass the checks above.
      return host.matches("[a-z0-9]([a-z0-9-]*[a-z0-9])?") && !host.matches("[0-9]+") && !host.startsWith("0x");
    } catch (Exception e) {
      return false;
    }
  }

  /**
   * Whether path is one of the few endpoints of the DAN remote API. GET may read the state;
   * POST may log in or out, send a message or answer a confirmation. Anything else is refused
   * so the app cannot be steered into calling arbitrary paths.
   */
  static boolean knownPath(String path, boolean post) {
    if (!post) return path.equals("/api/state");
    return path.equals("/api/login") || path.equals("/api/logout") || path.equals("/api/send")
        || path.equals("/api/confirm");
  }

  /**
   * Calls the DAN desktop API. A non-empty body means POST with a JSON body, otherwise GET.
   * token, if not empty, is sent as a Bearer credential. Redirects are never followed (a
   * redirect could carry the token to another host). The reply is capped at 8 MiB. Both HTTP
   * success and error statuses are returned as a Reply; only transport problems throw.
   */
  static Reply request(String base, String path, String token, String body) throws IOException {
    if (!allowed(base)) throw new IOException("Use the Tailscale address DAN shows, like 100.64.0.1:8765.");
    boolean post = !body.isEmpty();
    if (!knownPath(path, post)) throw new IOException("Bad request.");
    HttpURLConnection c = (HttpURLConnection) URI.create(base + path).toURL().openConnection();
    try {
      c.setInstanceFollowRedirects(false);
      c.setUseCaches(false);
      c.setConnectTimeout(8000);
      c.setReadTimeout(15000);
      // No connection reuse: the desktop server is simple and a fresh connection avoids stale ones.
      c.setRequestProperty("Connection", "close");
      if (!token.isEmpty()) c.setRequestProperty("Authorization", "Bearer " + token);
      if (post) {
        byte[] b = body.getBytes(StandardCharsets.UTF_8);
        c.setRequestMethod("POST");
        c.setDoOutput(true);
        c.setRequestProperty("Content-Type", "application/json");
        try (OutputStream o = c.getOutputStream()) {
          o.write(b);
        }
      }
      int status = c.getResponseCode();
      // For 4xx/5xx the body (often a JSON error message) is on the error stream, not the input one.
      InputStream in = status >= 400 ? c.getErrorStream() : c.getInputStream();
      ByteArrayOutputStream out = new ByteArrayOutputStream();
      // getErrorStream() may return null when there is no body.
      if (in != null) {
        try (InputStream i = in) {
          byte[] buf = new byte[8192];
          for (int n; (n = i.read(buf)) > 0; ) {
            out.write(buf, 0, n);
            if (out.size() > (8 << 20)) throw new IOException("DAN's reply was too large.");
          }
        }
      }
      return new Reply(status, new String(out.toByteArray(), StandardCharsets.UTF_8));
    } catch (java.net.SocketException | java.net.SocketTimeoutException | java.net.UnknownHostException e) {
      // Turn low-level socket errors into advice the user can act on.
      throw new IOException("Cannot reach DAN. Check that Tailscale is on and DAN is running.");
    } finally {
      c.disconnect();
    }
  }

  /** Whether link is an https URL whose path ends in .gguf. Downloads are never cleartext. */
  static boolean modelLink(String link) {
    try {
      URI u = new URI(link);
      return "https".equalsIgnoreCase(u.getScheme()) && u.getHost() != null && u.getPath() != null
          && u.getPath().toLowerCase(Locale.ROOT).endsWith(".gguf");
    } catch (Exception e) {
      return false;
    }
  }

  /** Clears a previous cancellation. Call before starting a new download with this object. */
  void beginDownload() {
    cancelled = false;
  }

  /**
   * Cancels the running download from any thread. The flag stops the loops; the connection is
   * disconnected on a new thread so the caller (typically the UI thread) never blocks on it, and
   * disconnecting is what unblocks a read that is waiting for data.
   */
  void cancelDownload() {
    cancelled = true;
    HttpURLConnection c = downloading;
    if (c != null) new Thread(c::disconnect).start();
  }

  /** A failure that trying again will not fix (so download() must not retry it). */
  private static final class Fatal extends IOException {
    Fatal(String m) {
      super(m);
    }
  }

  /** Downloads a GGUF model to `dest`, following HTTPS redirects only and resuming after network drops. */
  void download(String link, File dest, Progress progress) throws IOException {
    download(link, dest, "", progress);
  }

  /** The lowercase hex SHA-256 of a file, read in 64 KiB chunks so large models fit in memory. */
  static String sha256(File f) throws IOException {
    try (InputStream in = new java.io.FileInputStream(f)) {
      java.security.MessageDigest d = java.security.MessageDigest.getInstance("SHA-256");
      byte[] buf = new byte[1 << 16];
      for (int n; (n = in.read(buf)) > 0; ) d.update(buf, 0, n);
      StringBuilder b = new StringBuilder();
      for (byte x : d.digest()) b.append(String.format(Locale.ROOT, "%02x", x));
      return b.toString();
    } catch (java.security.NoSuchAlgorithmException e) {
      throw new IOException(e);
    }
  }

  /**
   * Downloads a model to dest. With a non-empty `sha256`, a file that does not match is discarded.
   *
   * <p>Data flow: bytes are written to dest + ".part" and only renamed to dest after every check
   * passes, so dest is either absent or a complete, verified file. Transient failures (dropped
   * connection, HTTP 5xx or 429) are retried with a growing pause; the ".part" file is kept
   * between attempts so each retry resumes with a Range request. A Fatal error (not GGUF, too
   * big, no space, bad link) stops at once. The ".part" file is always deleted at the end, whether
   * it succeeded (renamed away), failed or was cancelled.
   */
  void download(String link, File dest, String sha256, Progress progress) throws IOException {
    if (!modelLink(link)) throw new IOException("Use an https:// link to a .gguf file.");
    File part = new File(dest.getPath() + ".part");
    // Start clean: a stale part file from an earlier run could belong to a different model.
    part.delete();
    try {
      int failures = 0;
      for (;;) {
        long before = part.length();
        try {
          fetch(link, part, progress);
          break;
        } catch (Fatal e) {
          throw e;
        } catch (IOException e) {
          if (cancelled) throw e;
          // Made real progress (over 1 MiB) before failing, so this is not a stuck connection:
          // reset the failure count instead of giving up after five scattered drops.
          if (part.length() > before + (1 << 20)) failures = 0;
          if (++failures > 5) throw new IOException("Download failed. Check your internet connection and try again.");
          // Tell the UI we are waiting to retry.
          progress.update(-1, -1);
          // Back off 1 s, 2 s, 3 s... in 100 ms slices so cancel is noticed quickly.
          for (int i = 0; i < failures * 10 && !cancelled; i++) {
            try {
              Thread.sleep(100);
            } catch (InterruptedException x) {
              throw e;
            }
          }
          if (cancelled) throw e;
        }
      }
      // The digest is checked on the finished .part file before it can become the model.
      if (!sha256.isEmpty() && !sha256.equals(sha256(part)))
        throw new IOException("The download did not match the expected model, so it was removed.");
      if (cancelled) throw new IOException("Download cancelled.");
      if (!part.renameTo(dest)) throw new IOException("Could not save the model.");
    } catch (IOException e) {
      // A cancel surfaces as assorted errors (closed streams); report them all uniformly.
      if (cancelled) throw new IOException("Download cancelled.");
      throw e;
    } finally {
      downloading = null;
      part.delete();
    }
  }

  /**
   * One download attempt, resuming from the current size of the .part file. Handles redirects
   * by hand (HTTPS only, at most 8), the Range/Content-Range handshake, validation of the first
   * four bytes as the "GGUF" magic, size and free-space limits, and throttled progress updates.
   * Throws Fatal for problems a retry cannot fix and a plain IOException for retryable ones.
   */
  private void fetch(String link, File part, Progress progress) throws IOException {
    // Bytes already on disk from an earlier attempt; where this attempt resumes from.
    long done = part.length();
    HttpURLConnection c = null;
    try {
      URL url = URI.create(link).toURL();
      int s;
      for (int hops = 0; ; hops++) {
        // Checked on every hop so a redirect cannot downgrade us to cleartext.
        if (!url.getProtocol().equals("https")) throw new Fatal("The download left HTTPS.");
        c = (HttpURLConnection) url.openConnection();
        // Publish the connection so cancelDownload() can close it.
        downloading = c;
        if (cancelled) throw new IOException("Download cancelled.");
        c.setInstanceFollowRedirects(false);
        c.setConnectTimeout(15000);
        c.setReadTimeout(30000);
        // Ask for the raw file; compression would break byte counts and Range offsets.
        c.setRequestProperty("Accept-Encoding", "identity");
        if (done > 0) c.setRequestProperty("Range", "bytes=" + done + "-");
        s = c.getResponseCode();
        if (s >= 300 && s < 400 && hops < 8) {
          String next = c.getHeaderField("Location");
          if (next == null) throw new Fatal("Download failed.");
          @SuppressWarnings("deprecation") URL to = new URL(url, next);
          url = to;
          c.disconnect();
          continue;
        }
        // Server trouble or rate limiting: worth retrying.
        if (s >= 500 || s == 429) throw new IOException("HTTP " + s);
        // The server says our resume offset is invalid: drop the part file and retry from zero.
        if (s == 416 && done > 0) {
          part.delete();
          throw new IOException("HTTP 416");
        }
        // Only 200 (whole file) or, when resuming, 206 (the rest) are acceptable.
        if (s != 200 && !(s == 206 && done > 0)) throw new Fatal("Download failed (HTTP " + s + ").");
        break;
      }
      long len = c.getContentLengthLong(), total = len;
      if (s == 206) {
        // Resuming: the server must be continuing exactly where we asked, or the file would be
        // corrupt. Content-Range looks like "bytes START-END/TOTAL".
        String range = c.getHeaderField("Content-Range");
        if (range == null || !range.startsWith("bytes " + done + "-")) {
          part.delete();
          throw new IOException("Bad range.");
        }
        String all = range.substring(range.indexOf('/') + 1);
        // TOTAL may be "*" (unknown); fall back to done + remaining length, else unknown (-1).
        total = all.matches("[0-9]{1,15}") ? Long.parseLong(all) : len > 0 ? done + len : -1;
      } else {
        // The server ignored Range and is sending the whole file again, so start over.
        done = 0;
      }
      if (total > MAX_MODEL) throw new Fatal("That model is too large for a phone.");
      // Require the remaining bytes plus a 64 MiB margin to be free before writing anything.
      if (total > 0 && part.getParentFile().getUsableSpace() < total - done + (64 << 20))
        throw new Fatal("Not enough free space for that model.");
      // Time of the last progress callback, to limit updates to about four a second.
      long shown = 0;
      // The first four bytes of the file, collected across chunks, to check the GGUF magic.
      byte[] head = new byte[4];
      // Append when resuming; truncate (done == 0) when starting over.
      try (InputStream in = c.getInputStream(); OutputStream out = new FileOutputStream(part, done > 0)) {
        byte[] buf = new byte[1 << 16];
        for (int n; (n = in.read(buf)) > 0; ) {
          if (cancelled) throw new IOException("Download cancelled.");
          // Copy any of the first four file bytes in this chunk into head...
          for (int i = 0; done + i < 4 && i < n; i++) head[(int) done + i] = buf[i];
          // ...and reject the file as soon as those four bytes are known and are not "GGUF",
          // before wasting time and storage on something that is not a model.
          if (done < 4 && done + n >= 4 && !new String(head, StandardCharsets.US_ASCII).equals("GGUF"))
            throw new Fatal("That file is not a GGUF model.");
          out.write(buf, 0, n);
          done += n;
          // Guards against servers that send more than they promised (or no length at all).
          if (done > MAX_MODEL) throw new Fatal("That model is too large for a phone.");
          long now = System.currentTimeMillis();
          if (now - shown > 250) {
            shown = now;
            progress.update(done, total);
          }
        }
      }
      // A clean end of stream before the promised length means the connection was cut: retry.
      if (total > 0 && done != total) throw new IOException("The download was cut off.");
      // A file shorter than the 4-byte magic was never checked above.
      if (done < 4) throw new Fatal("That file is not a GGUF model.");
    } finally {
      downloading = null;
      if (c != null) c.disconnect();
    }
  }
}
