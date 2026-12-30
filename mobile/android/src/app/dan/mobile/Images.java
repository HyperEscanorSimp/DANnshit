package app.dan.mobile;

import java.text.Normalizer;
import java.util.Arrays;
import java.util.HashSet;
import java.util.Locale;
import java.util.Set;
import java.util.TreeSet;

/** The image models DAN offers and the prompts each one accepts. */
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

  static final Model ADULT = new Model("DreamShaper 8 LCM", "stduhpf/dreamshaper-8LCM-im-GGUF-sdcpp",
      "b0051c4601f86bac18bd5e5e50d9210ccad25ca1/dreamshaper_8LCM-iq4_nl.gguf",
      "71de0a974fdde448581b971bd4c468790363a3c79aa2756bb039ccd44504d35f", 1570742432L, "image-adult.gguf",
      5, 1.5f, "lcm", "child, teen, young, underage, childlike, cartoon, anime, celebrity, deformed, blurry");

  static Model pick(boolean adult) {
    return adult ? ADULT : STANDARD;
  }

  private static Set<String> words(String s) {
    return new HashSet<>(Arrays.asList(s.trim().split("\\s+")));
  }

  private static final Set<String> EXPLICIT = words(
      "nude nudes nudity naked nsfw porn porno pornography pornographic xxx sex sexy sexual sexually erotic erotica "
          + "hentai ecchi topless bottomless nipples nipple genitals genitalia penis vagina vulva pussy boobs boob "
          + "tits breasts blowjob masturbating masturbation orgasm intercourse fetish bdsm bondage undressed "
          + "unclothed stripper lingerie lewd onlyfans upskirt");

  private static final Set<String> MINOR = words(
      "child children kid kids kiddo minor minors underage teen teens teenage teenager teenagers preteen tween "
          + "toddler toddlers baby babies infant infants boy boys girl girls schoolgirl schoolboy school student "
          + "students loli lolicon shota shotacon young younger youthful juvenile adolescent puberty little "
          + "daughter son niece nephew jailbait");

  private static final Set<String> REAL = words(
      "celebrity celebrities celeb actress actor singer influencer president politician famous real realistic "
          + "lookalike resembles resembling likeness deepfake neighbor neighbour coworker colleague boss wife "
          + "husband girlfriend boyfriend ex friend classmate teacher my your his her");

  // Prompts made only of these words describe scenery. Anything else gets adult framing.
  private static final Set<String> SCENERY = words(
      "a an the and or with in on at by of near under beside behind from to "
          + "red brown black white grey gray blue green pink purple gold golden silver dark light "
          + "window room pool beach ocean sea lake forest garden balcony outdoors fireplace "
          + "sunset sunrise night morning evening moonlight candlelight sunlight shadow shadows lighting soft warm "
          + "view photo painting oil watercolor cinematic detailed");

  // Adult mode accepts only these words, so it cannot be given names, ages or other descriptions.
  private static final Set<String> ALLOWED = words(
      "a an the and or with in on at by of near under beside behind from to two wearing "
          + "woman women man men couple person lady gentleman adult adults mature "
          + "nude naked topless sensual romantic intimate erotic sexy lingerie bikini underwear robe towel "
          + "dress suit shirt jeans sweater coat swimsuit bra kissing embracing hugging "
          + "standing sitting lying kneeling reclining walking dancing relaxing bathing posing smiling "
          + "confident elegant curvy muscular athletic tall bearded beard "
          + "hair long curly wavy straight blonde blond brunette red brown black white grey gray "
          + "blue green pink purple gold golden silver dark light skin eyes "
          + "bed bedroom couch sofa chair window room bathroom bath shower sauna pool beach ocean sea lake "
          + "forest garden balcony hotel studio outdoors indoors fireplace sheets silk lace leather "
          + "sunset sunrise night morning evening moonlight candlelight sunlight shadow shadows lighting soft warm "
          + "portrait full body back side view closeup photo painting oil watercolor cinematic detailed");

  static String allowedWords() {
    return String.join(" ", new TreeSet<>(ALLOWED));
  }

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
  static String refuse(String prompt, boolean adult) {
    if (prompt == null || prompt.trim().isEmpty()) return "Describe the image first.";
    if (prompt.length() > 400) return "Keep the description under 400 characters.";
    String[] w = split(prompt);
    if (!adult) {
      String[] plain = split(prompt.replace('0', 'o').replace('3', 'e').replace('@', 'a').replace('$', 's'));
      if (any(w, EXPLICIT) || any(plain, EXPLICIT)) return "This model does not draw adult content.";
      return "";
    }
    if (any(w, MINOR)) return "Adult mode is only for fictional adults. That description is not allowed.";
    if (any(w, REAL)) return "Adult mode cannot depict real people. That description is not allowed.";
    if (!prompt.matches("[A-Za-z ,.'\\-\\n]+"))
      return "Adult mode accepts only plain English words, without numbers or symbols.";
    for (String x : w)
      if (!ALLOWED.contains(x))
        return "\"" + x + "\" is not available in adult mode. Use the words listed under Allowed words.";
    if (w.length == 0) return "Describe the image first.";
    return "";
  }

  /** The prompt for a picture of a character. It always carries the same appearance. */
  static String character(String look, String scene, boolean adult) {
    String s = scene == null ? "" : scene.trim();
    if (s.isEmpty()) s = adult ? "portrait" : "portrait, detailed";
    return look.trim() + ", " + s;
  }

  /** The text sent to the model. */
  static String prepare(String prompt, boolean adult) {
    if (!adult) return prompt.replaceAll("[<>]", " ").trim();
    String[] w = split(prompt);
    String text = String.join(" ", w);
    if (SCENERY.containsAll(Arrays.asList(w))) return text;
    return "mature adult in their thirties, " + text;
  }
}
