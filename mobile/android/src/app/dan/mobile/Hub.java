package app.dan.mobile;

import java.io.ByteArrayOutputStream;
import java.io.IOException;
import java.io.InputStream;
import java.net.HttpURLConnection;
import java.net.URL;
import java.net.URLDecoder;
import java.nio.charset.StandardCharsets;
import java.util.List;
import java.util.Locale;
import java.util.regex.Matcher;
import java.util.regex.Pattern;

/**
 * Finds GGUF chat models on Hugging Face and picks one that suits this phone.
 *
 * <p>Data flow: the user pastes a link or "owner/repo" text; {@link #parse} extracts the repo
 * (and maybe a specific file); {@link #fetch} downloads the repo's JSON listing; the UI turns
 * that into {@link Entry} objects, filters them with {@link #notChat} and {@link #usable}, and
 * {@link #best} chooses the file with the best quality that fits in {@link #memoryLimit} and
 * {@link #diskLimit}. {@link #url} and {@link #localName} then give the download address and the
 * on-device file name, and Net does the actual download. Everything except fetch() is pure and
 * is covered by mobile/tests/HubTest.java.
 */
final class Hub {
  /** One candidate model file in a repository. */
  static final class Entry {
    // path: file path inside the repo. sha256: lowercase hex digest, or "" if unknown.
    final String path, sha256;
    // Size in bytes.
    final long size;

    Entry(String path, long size, String sha256) {
      this.path = path;
      this.size = size;
      // Only a well-formed digest is kept; anything else becomes "" so a bogus value from the
      // server can never make a download fail its checksum comparison in a confusing way.
      this.sha256 = sha256.matches("[0-9a-f]{64}") ? sha256 : "";
    }
  }

  // Accepts "owner/repo", a huggingface.co or hf.co URL (with optional scheme and www), and the
  // /resolve/REV/FILE and /blob/REV/FILE forms. Groups: 1 = owner, 2 = repo, 3 = file path when
  // the link points at a specific file. Trailing slashes, queries and fragments are ignored.
  private static final Pattern REPO = Pattern.compile(
      "(?i)^(?:(?:https?://)?(?:www\\.)?(?:huggingface\\.co|hf\\.co)/)?([A-Za-z0-9][A-Za-z0-9._-]*)/([A-Za-z0-9][A-Za-z0-9._-]*)"
          + "(?:/(?:(?:resolve|blob)/[^/]+/([^?#]+)|[^?#]*))?/?(?:[?#].*)?$");

  /**
   * Reads what the user typed. Returns {owner/repo, wanted file or ""}, or null if the text is
   * not a Hugging Face model reference.
   */
  static String[] parse(String text) {
    Matcher m = REPO.matcher(text.trim());
    if (!m.matches()) return null;
    String owner = m.group(1).toLowerCase(Locale.ROOT);
    // "huggingface.co/datasets/x" would otherwise parse as owner "datasets"; those namespaces
    // are not models.
    if (owner.equals("datasets") || owner.equals("spaces") || owner.equals("models")) return null;
    String want = m.group(3) == null ? "" : m.group(3);
    try {
      // URLDecoder turns "+" into a space, but in a path "+" is literal, so it is pre-escaped.
      want = URLDecoder.decode(want.replace("+", "%2B"), "UTF-8");
    } catch (Exception e) {
      return null;
    }
    return new String[] {m.group(1) + "/" + m.group(2), want};
  }

  /**
   * The direct download URL of a file. rev is used only if it is a full 40-hex commit hash
   * (which pins the exact bytes listed by the API); otherwise "main" is used. Every byte of the
   * UTF-8 path outside the unreserved set is percent-encoded, which keeps spaces, "?" and "#"
   * in file names from changing the meaning of the URL.
   */
  static String url(String repo, String rev, String path) {
    StringBuilder b = new StringBuilder("https://huggingface.co/" + repo + "/resolve/"
        + (rev.matches("[0-9a-f]{40}") ? rev : "main") + "/");
    for (byte x : path.getBytes(StandardCharsets.UTF_8)) {
      char c = (char) (x & 0xff);
      if ((c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || (c >= '0' && c <= '9') || "-._~/".indexOf(c) >= 0) b.append(c);
      else b.append(String.format(Locale.ROOT, "%%%02X", x & 0xff));
    }
    return b.toString();
  }

  /**
   * A safe local file name for a model: only the last path segment, with unusual characters
   * replaced by "_", leading dots/underscores removed (no hidden files), ".gguf" stripped and
   * re-added once, and the length capped at 100 characters keeping the tail (which usually holds
   * the quantisation name). Never contains a path separator.
   */
  static String localName(String path) {
    String n = path.substring(path.lastIndexOf('/') + 1).replaceAll("[^A-Za-z0-9._-]", "_").replaceAll("^[._]+", "");
    if (n.toLowerCase(Locale.ROOT).endsWith(".gguf")) n = n.substring(0, n.length() - 5);
    if (n.length() > 100) n = n.substring(n.length() - 100);
    return (n.isEmpty() ? "model" : n) + ".gguf";
  }

  /**
   * Whether a repository looks like it holds something other than a chat model (an image or
   * video generator, an embedding or encoder model). It checks, in order: the Hugging Face
   * pipeline tag, the GGUF architecture name, and keywords in the repo name, library and tags.
   */
  static boolean notChat(String repo, String pipeline, String library, String arch, String tags) {
    String p = pipeline.toLowerCase(Locale.ROOT), a = arch.toLowerCase(Locale.ROOT);
    String all = (repo + " " + library + " " + tags).toLowerCase(Locale.ROOT);
    // A known pipeline that is not a text-chat one is rejected; an empty pipeline is unknown.
    if (!p.isEmpty() && !p.matches("text-generation|text2text-generation|image-text-to-text|any-to-any|conversational|image-to-text|video-text-to-text"))
      return true;
    // Architectures of diffusion models and text encoders that the chat engine cannot run.
    if (a.matches("flux.*|sd.*|wan|wan2.*|qwen_image|qwenimage|lumina.*|hidream.*|chroma|aura|ltxv|hyvid|z_image|zimage|cosmos.*|clip|t5encoder|bert|nomic-bert.*|jina-bert.*"))
      return true;
    // (?s) lets "." cross newlines in case tags contain them.
    return all.matches("(?s).*(diffusers|text-to-image|image-to-image|text-to-video|stable-diffusion|sdcpp|sdxs|dreamshaper|qwen-image).*");
  }

  /**
   * Whether a file is a single, self-contained model: a .gguf with a known positive size and no
   * path traversal, and not an auxiliary file (vision projector, importance matrix, draft or
   * speculative-decoding model, vocab, LoRA, VAE), a shard of a split model ("-of-0"), or one of
   * the old interleaved ARM quantisations the current engine no longer loads.
   */
  static boolean usable(Entry e) {
    String n = e.path.toLowerCase(Locale.ROOT);
    if (!n.endsWith(".gguf") || e.size <= 0 || n.contains("..")) return false;
    // Judge the file name only, so a folder called "draft" does not exclude everything in it.
    n = n.substring(n.lastIndexOf('/') + 1);
    for (String bad : new String[] {"mmproj", "imatrix", "-of-0", "mtp-", "-mtp", "draft", "eagle", "vocab", "lora",
        "projector", "q4_0_4_4", "q4_0_4_8", "q4_0_8_8", "vae"})
      if (n.contains(bad)) return false;
    return true;
  }

  // Scores a file by its quantisation, higher being preferred. Unquantised f32/f16 score lowest
  // because they are huge and slow on a phone; Q4_K_M scores highest; very low-bit quants lose
  // too much quality; unrecognised names get a neutral 4.
  private static int rank(String path) {
    String n = path.toLowerCase(Locale.ROOT);
    n = n.substring(n.lastIndexOf('/') + 1);
    if (n.contains("f32")) return 0;
    if (n.contains("f16")) return 1;
    // On a phone Q4_K_M is the best balance of speed and quality.
    if (n.contains("q4_k_m") || n.contains("qad")) return 9;
    if (n.contains("q5")) return 8;
    if (n.contains("q4")) return 7;
    if (n.contains("q6")) return 6;
    if (n.contains("q8")) return 5;
    if (n.contains("q3")) return 3;
    if (n.contains("q2") || n.contains("q1")) return 1;
    return 4;
  }

  /**
   * The largest model this phone can run: 45% of RAM (the rest is needed by Android, the app and
   * the model's working memory), capped at the download limit Net.MAX_MODEL. Never negative.
   */
  static long memoryLimit(long ram) {
    return Math.max(0, Math.min(Net.MAX_MODEL, (long) (ram * 0.45)));
  }

  /** How many bytes a download may use: free storage minus a 300 MiB safety margin. */
  static long diskLimit(long free) {
    return Math.max(0, free - (300L << 20));
  }

  /** Why a file does not fit, or "". Memory is checked before storage. */
  static String misfit(long size, long ram, long free) {
    if (size > memoryLimit(ram)) return "too large for this phone's memory";
    if (size > diskLimit(free)) return "not enough free storage";
    return "";
  }

  /**
   * Picks the index of the file to offer by default, or -1 if the list is empty or nothing fits.
   * Files that do not fit are skipped. Among the rest, those within a comfortable budget (at most
   * 2.6 GB, so the default stays fast on phones with lots of RAM) compete on quantisation rank,
   * with the larger file winning ties. If every fitting file is over that budget, the smallest
   * fitting one is returned as the least bad choice.
   */
  static int best(List<Entry> files, long ram, long free) {
    long budget = Math.min(memoryLimit(ram), 2600000000L);
    int best = -1, smallest = -1;
    for (int i = 0; i < files.size(); i++) {
      Entry e = files.get(i);
      if (!misfit(e.size, ram, free).isEmpty()) continue;
      // Track the smallest fitting file as the fallback.
      if (smallest < 0 || e.size < files.get(smallest).size) smallest = i;
      if (e.size > budget) continue;
      if (best < 0) best = i;
      else {
        Entry b = files.get(best);
        int r = rank(e.path), o = rank(b.path);
        if (r > o || (r == o && e.size > b.size)) best = i;
      }
    }
    return best >= 0 ? best : smallest;
  }

  /**
   * Downloads the JSON description of a repository (file list with sizes, checksums, pipeline
   * tag, tags) from the Hugging Face API and returns it as text for the caller to parse.
   * Redirects are followed by hand, at most 5, and only if they stay on https://huggingface.co,
   * so a redirect cannot send the request elsewhere. The reply is capped at 16 MiB. Every
   * failure is reported as an IOException with a message fit to show the user.
   */
  @SuppressWarnings("deprecation")
  static String fetch(String repo) throws IOException {
    URL url = new URL("https://huggingface.co/api/models/" + repo + "?blobs=true");
    HttpURLConnection c = null;
    try {
      for (int hops = 0; ; hops++) {
        c = (HttpURLConnection) url.openConnection();
        c.setInstanceFollowRedirects(false);
        c.setConnectTimeout(10000);
        c.setReadTimeout(20000);
        int s = c.getResponseCode();
        String next = c.getHeaderField("Location");
        if (s >= 300 && s < 400 && hops < 5 && next != null) {
          url = new URL(url, next);
          if (!"https".equals(url.getProtocol()) || !"huggingface.co".equals(url.getHost()))
            throw new Missing("Unexpected reply from Hugging Face.");
          c.disconnect();
          continue;
        }
        // Private and nonexistent repos look the same to an anonymous caller.
        if (s == 401 || s == 403 || s == 404) throw new Missing("Hugging Face has no public repository named " + repo + ".");
        if (s != 200) throw new Missing("Hugging Face answered with HTTP " + s + ". Try again later.");
        break;
      }
      ByteArrayOutputStream out = new ByteArrayOutputStream();
      try (InputStream in = c.getInputStream()) {
        byte[] buf = new byte[1 << 15];
        for (int n; (n = in.read(buf)) > 0; ) {
          out.write(buf, 0, n);
          // Stop reading a huge listing rather than exhausting the phone's memory.
          if (out.size() > (16 << 20)) throw new Missing("That repository is too large to list.");
        }
      }
      return new String(out.toByteArray(), StandardCharsets.UTF_8);
    } catch (Missing e) {
      // Already carries a specific message.
      throw e;
    } catch (IOException e) {
      // Any other I/O failure is almost always a connectivity problem.
      throw new IOException("Could not reach Hugging Face. Check your internet connection.");
    } finally {
      if (c != null) c.disconnect();
    }
  }

  // A failure with a message that is already user-ready, so fetch() must not replace it with the
  // generic connectivity message.
  private static final class Missing extends IOException {
    Missing(String m) {
      super(m);
    }
  }
}
