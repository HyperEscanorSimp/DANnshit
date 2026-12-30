package app.dan.mobile;

import java.io.File;
import java.text.Normalizer;
import java.util.Arrays;
import java.util.HashSet;
import java.util.Locale;
import java.util.Set;

/** The image model DAN offers and the prompts it accepts. */
final class Images {
  static final class Model {
    final String name, url, sha256, file, sampler, negative;
    final long bytes;
    final int steps;
    final float cfg;

    Model(String name, String repo, String path, String sha256, long bytes, String file, int steps, float cfg,
        String sampler, String negative) {
      this.name = name;
      this.url = "https://huggingface.co/" + repo + "/resolve/" + path;
      this.sha256 = sha256;
      this.bytes = bytes;
      this.file = file;
      this.steps = steps;
      this.cfg = cfg;
      this.sampler = sampler;
      this.negative = negative;
    }
  }

  static final int SIZE = 512;

  static final Model STANDARD = new Model("SDXS 512", "concedo/sdxs-512-tinySDdistilled-GGUF",
      "3144d898d61492f8382ffcabec055733fc5b2a0e/sdxs-512-tinySDdistilled_Q8_0.gguf",
      "409ab23582ee074c6b9d5395784fc0741b0599fb9d138686c69087c71678eb6a", 682847200L, "image-sdxs.gguf",
      1, 1f, "", "");

  /** Deletes what the adult mode of versions 1.2 to 1.4 left behind. */
  static void dropLeftovers(File dir, boolean adultAvatar) {
    for (String n : new String[] {"image-adult.gguf", "image-adult.gguf.part", "last-adult.jpg"}) new File(dir, n).delete();
    if (adultAvatar) new File(dir, "avatar.jpg").delete();
  }

  private static Set<String> words(String s) {
    return new HashSet<>(Arrays.asList(s.trim().split("\\s+")));
  }

  private static final Set<String> EXPLICIT = words(
      "nude nudes nudity naked nsfw porn porno pornography pornographic xxx sex sexy sexual sexually erotic erotica "
          + "hentai ecchi topless bottomless nipples nipple genitals genitalia penis vagina vulva pussy boobs boob "
          + "tits breasts blowjob masturbating masturbation orgasm intercourse fetish bdsm bondage undressed "
          + "unclothed stripper lingerie lewd onlyfans upskirt");

  private static final Set<String> ABUSE = words("loli lolita lolicon shota shotacon jailbait pedo pedophile cunny");

  private static final Set<String> MINOR = words(
      "child children kid kids minor minors underage preteen teen teens teenager teenage toddler infant baby babies "
          + "schoolgirl schoolboy loli lolita shota lolicon shotacon jailbait pedo pedophile cunny little young "
          + "girl boy student school");

  private static String[] split(String s) {
    String n = Normalizer.normalize(s, Normalizer.Form.NFKD).replaceAll("\\p{M}", "").toLowerCase(Locale.ROOT);
    n = n.replaceAll("[^a-z0-9]+", " ").trim();
    return n.isEmpty() ? new String[0] : n.split(" ");
  }

  private static boolean any(String[] w, Set<String> set) {
    for (String x : w) if (set.contains(x)) return true;
    return false;
  }

  /** Returns why a prompt is refused, or "" if it may be drawn. */
  static String refuse(String prompt) {
    if (prompt == null || prompt.trim().isEmpty()) return "Describe the image first.";
    if (prompt.length() > 400) return "Keep the description under 400 characters.";
    String[] w = split(prompt);
    String[] plain = split(prompt.replace('0', 'o').replace('3', 'e').replace('@', 'a').replace('$', 's'));
    boolean sexual = any(w, EXPLICIT) || any(plain, EXPLICIT);
    boolean minor = any(w, MINOR) || any(plain, MINOR);
    // Adult content is allowed; anything pairing sexual content with a minor or youthful subject is not.
    if (sexual && minor) return "This model does not draw sexual content involving minors.";
    if (any(w, ABUSE) || any(plain, ABUSE)) return "This model does not draw sexual content involving minors.";
    return "";
  }

  /** The prompt for a picture of a character. It always carries the same appearance. */
  static String character(String look, String scene) {
    String s = scene == null ? "" : scene.trim();
    if (s.isEmpty()) s = "portrait, detailed";
    return look.trim() + ", " + s;
  }

  /** The text sent to the model. */
  static String prepare(String prompt) {
    return prompt.replaceAll("[<>]", " ").trim();
  }
}
