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

/** Network access for the DAN app. */
final class Net {
  static final long MAX_MODEL = 4L << 30;

  interface Progress {
    void update(long done, long total);
  }

  static final class Reply {
    final int status;
    final String body;

    Reply(int status, String body) {
      this.status = status;
      this.body = body;
    }
  }

  private volatile boolean cancelled;
  private volatile HttpURLConnection downloading;

  /** Plain HTTP is allowed only over Tailscale or this device; anything else needs HTTPS. */
  static boolean allowed(String base) {
    try {
      URI u = new URI(base);
      String scheme = u.getScheme(), host = u.getHost();
      if (scheme == null || host == null || u.getRawUserInfo() != null || u.getRawQuery() != null
          || u.getRawFragment() != null || !(u.getRawPath() == null || u.getRawPath().isEmpty())) return false;
      if (scheme.equals("https")) return true;
      if (!scheme.equals("http")) return false;
      host = host.toLowerCase(Locale.ROOT);
      if (host.equals("localhost") || host.equals("127.0.0.1") || host.endsWith(".ts.net")) return true;
      if (host.matches("[0-9]+\\.[0-9]+\\.[0-9]+\\.[0-9]+")) {
        String[] p = host.split("\\.");
        for (String s : p) if (s.length() > 3 || Integer.parseInt(s) > 255) return false;
        int a = Integer.parseInt(p[0]), b = Integer.parseInt(p[1]);
        return a == 100 && b >= 64 && b <= 127;
      }
      // A bare MagicDNS machine name.
      return host.matches("[a-z0-9]([a-z0-9-]*[a-z0-9])?") && !host.matches("[0-9]+") && !host.startsWith("0x");
    } catch (Exception e) {
      return false;
    }
  }

  static boolean knownPath(String path, boolean post) {
    if (!post) return path.equals("/api/state");
    return path.equals("/api/login") || path.equals("/api/logout") || path.equals("/api/send")
        || path.equals("/api/confirm");
  }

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
      InputStream in = status >= 400 ? c.getErrorStream() : c.getInputStream();
      ByteArrayOutputStream out = new ByteArrayOutputStream();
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
      throw new IOException("Cannot reach DAN. Check that Tailscale is on and DAN is running.");
    } finally {
      c.disconnect();
    }
  }

  static boolean modelLink(String link) {
    try {
      URI u = new URI(link);
      return "https".equalsIgnoreCase(u.getScheme()) && u.getHost() != null && u.getPath() != null
          && u.getPath().toLowerCase(Locale.ROOT).endsWith(".gguf");
    } catch (Exception e) {
      return false;
    }
  }

  void beginDownload() {
    cancelled = false;
  }

  void cancelDownload() {
    cancelled = true;
    HttpURLConnection c = downloading;
    if (c != null) new Thread(c::disconnect).start();
  }

  /** Downloads a GGUF model to `dest`, following HTTPS redirects only. */
  void download(String link, File dest, Progress progress) throws IOException {
    if (!modelLink(link)) throw new IOException("Use an https:// link to a .gguf file.");
    File part = new File(dest.getPath() + ".part");
    HttpURLConnection c = null;
    try {
      URL url = URI.create(link).toURL();
      for (int hops = 0; ; hops++) {
        if (!url.getProtocol().equals("https")) throw new IOException("The download left HTTPS.");
        c = (HttpURLConnection) url.openConnection();
        downloading = c;
        c.setInstanceFollowRedirects(false);
        c.setConnectTimeout(15000);
        c.setReadTimeout(30000);
        c.setRequestProperty("Accept-Encoding", "identity");
        int s = c.getResponseCode();
        if (s >= 300 && s < 400 && hops < 8) {
          String next = c.getHeaderField("Location");
          if (next == null) throw new IOException("Download failed.");
          @SuppressWarnings("deprecation") URL to = new URL(url, next);
          url = to;
          c.disconnect();
          continue;
        }
        if (s != 200) throw new IOException("Download failed (HTTP " + s + ").");
        break;
      }
      long total = c.getContentLengthLong(), done = 0, shown = 0;
      if (total > MAX_MODEL) throw new IOException("That model is too large for a phone.");
      if (total > 0 && dest.getParentFile().getUsableSpace() < total + (64 << 20))
        throw new IOException("Not enough free space for that model.");
      byte[] head = new byte[4];
      try (InputStream in = c.getInputStream(); OutputStream out = new FileOutputStream(part)) {
        byte[] buf = new byte[1 << 16];
        for (int n; (n = in.read(buf)) > 0; ) {
          if (cancelled) throw new IOException("Download cancelled.");
          for (int i = 0; done + i < 4 && i < n; i++) head[(int) done + i] = buf[i];
          if (done < 4 && done + n >= 4 && !new String(head, StandardCharsets.US_ASCII).equals("GGUF"))
            throw new IOException("That file is not a GGUF model.");
          out.write(buf, 0, n);
          done += n;
          if (done > MAX_MODEL) throw new IOException("That model is too large for a phone.");
          long now = System.currentTimeMillis();
          if (now - shown > 250) {
            shown = now;
            progress.update(done, total);
          }
        }
      }
      if (cancelled) throw new IOException("Download cancelled.");
      if (done < 4 || (total > 0 && done != total)) throw new IOException("The download was cut off.");
      if (!part.renameTo(dest)) throw new IOException("Could not save the model.");
    } catch (IOException e) {
      if (cancelled) throw new IOException("Download cancelled.");
      throw e;
    } finally {
      downloading = null;
      if (c != null) c.disconnect();
      part.delete();
    }
  }
}
