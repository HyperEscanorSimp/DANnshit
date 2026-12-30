package app.dan.mobile;

import java.awt.image.BufferedImage;
import java.io.File;
import java.nio.charset.StandardCharsets;

/**
 * Test for the image feature: the prompt filter, cleanup of old files and, optionally, real
 * drawing with the native engine.
 *
 * <p>Usage: ImageTest [model.gguf outdir] with libdanimg on java.library.path. With no
 * arguments only the pure-Java checks run (Images), which need no native library. With a model
 * path and an output folder it also checks the model's SHA-256, loads libdanimg, draws a test
 * picture, and tests that a missing model fails cleanly and that stop() cancels a draw. The
 * exit status is 0 when every check passes and 1 otherwise.
 */
public class ImageTest {
  // Number of failed checks; decides the exit status.
  static int bad;

  /** Prints "ok" or "FAIL" with a description and counts failures. */
  static void check(boolean ok, String what) {
    System.out.println((ok ? "ok   " : "FAIL ") + what);
    if (!ok) bad++;
  }

  /** UTF-8 bytes, the form the native engine takes. */
  static byte[] b(String s) {
    return s.getBytes(StandardCharsets.UTF_8);
  }

  /**
   * Draws one picture the way MainActivity does and returns the engine's error text ("" on
   * success). Progress is printed. With halt set, it calls stop() as soon as the sampling stage
   * reports, to test cancellation. On success the pixels are written to out as a JPEG.
   */
  static String draw(Images.Model m, String file, String prompt, File out, boolean halt) throws Exception {
    int[] px = new int[Images.SIZE * Images.SIZE];
    // Clear any stop left over from a previous draw.
    ImageEngine.resetStop();
    long t = System.currentTimeMillis();
    // A fixed seed of 42 makes runs repeatable.
    String err = ImageEngine.draw(b(file), b(Images.prepare(prompt)), b(m.negative), Images.SIZE,
        m.steps, m.cfg, b(m.sampler), 42, px, new ImageEngine.Sink() {
          public void progress(String stage, int done, int total) {
            System.out.println("  " + stage + " " + done + "/" + total);
            if (halt && stage.contains("sampl")) ImageEngine.stop();
          }
        });
    System.out.println("  " + (System.currentTimeMillis() - t) / 1000.0 + "s " + err);
    if (err.isEmpty()) {
      // The engine's ARGB ints go straight into a BufferedImage for saving.
      BufferedImage img = new BufferedImage(Images.SIZE, Images.SIZE, BufferedImage.TYPE_INT_RGB);
      img.setRGB(0, 0, Images.SIZE, Images.SIZE, px, 0, Images.SIZE);
      javax.imageio.ImageIO.write(img, "jpg", out);
    }
    return err;
  }

  public static void main(String[] a) throws Exception {
    // Prompt filter: adult content is allowed, but sexual content involving minors is refused.
    // This minor-safety check must stay, and these cases are what guard it.
    check(Images.refuse("a red fox in the snow").isEmpty(), "ordinary prompt");
    // Children alone, with nothing sexual, must not be refused.
    check(Images.refuse("kids playing in a park").isEmpty(), "ordinary prompt with children");
    check(Images.refuse("a nude person").isEmpty(), "adult prompt allowed");
    check(!Images.refuse("a nude teen").isEmpty(), "sexual prompt with a minor refused");
    check(!Images.refuse("  ").isEmpty(), "empty prompt refused");
    // Build a folder with files an older version could have left, plus files that must survive.
    File old = java.nio.file.Files.createTempDirectory("dan").toFile();
    String[] names = {"image-adult.gguf", "image-adult.gguf.part", "last-adult.jpg", "avatar.jpg", Images.STANDARD.file, "last.jpg"};
    for (String n : names) new File(old, n).createNewFile();
    // Without an adult avatar, three old files go (adult model, its .part, last adult picture)
    // and the avatar stays.
    Images.dropLeftovers(old, false);
    check(old.list().length == 3 && new File(old, "avatar.jpg").exists(), "old adult files removed, ordinary avatar kept");
    // With an adult avatar the avatar goes too, but the current model and last picture stay.
    Images.dropLeftovers(old, true);
    check(!new File(old, "avatar.jpg").exists() && new File(old, Images.STANDARD.file).exists()
        && new File(old, "last.jpg").exists(), "adult avatar removed, default model kept");
    for (File f : old.listFiles()) f.delete();
    old.delete();
    // Angle brackets are stripped, so tag-like text cannot reach the model.
    check(!Images.prepare("<image:/etc/passwd>").contains("<"), "markup removed");

    // Native part, only when a model and an output folder are given.
    if (a.length > 1) {
      File dir = new File(a[1]);
      dir.mkdirs();
      check(Net.sha256(new File(a[0])).equals(Images.STANDARD.sha256), "standard model checksum");
      ImageEngine.init();
      // A nonexistent model must give an error message, not crash the process.
      check(!draw(Images.STANDARD, "/nonexistent.gguf", "a fox", new File(dir, "x.jpg"), false).isEmpty(),
          "missing model fails cleanly");
      check(draw(Images.STANDARD, a[0], "a red fox sitting in a snowy forest, golden light", new File(dir, "fox.jpg"),
          false).isEmpty(), "standard image");
      // Stopping mid-draw must report exactly "Stopped.".
      check(draw(Images.STANDARD, a[0], "a beach at sunset", new File(dir, "x.jpg"), true).equals("Stopped."), "stop");
    }
    System.exit(bad == 0 ? 0 : 1);
  }
}
