package app.dan.mobile;

import java.awt.image.BufferedImage;
import java.io.File;
import java.nio.charset.StandardCharsets;

/** Usage: ImageTest [standard.gguf adult.gguf outdir] with libdanimg on java.library.path. */
public class ImageTest {
  static int bad;

  static void check(boolean ok, String what) {
    System.out.println((ok ? "ok   " : "FAIL ") + what);
    if (!ok) bad++;
  }

  static byte[] b(String s) {
    return s.getBytes(StandardCharsets.UTF_8);
  }

  static String draw(Images.Model m, String file, String prompt, File out, boolean halt) throws Exception {
    int[] px = new int[Images.SIZE * Images.SIZE];
    ImageEngine.resetStop();
    long t = System.currentTimeMillis();
    String err = ImageEngine.draw(b(file), b(Images.prepare(prompt, m == Images.ADULT)), b(m.negative), Images.SIZE,
        m.steps, m.cfg, b(m.sampler), 42, px, new ImageEngine.Sink() {
          public void progress(String stage, int done, int total) {
            System.out.println("  " + stage + " " + done + "/" + total);
            if (halt && stage.contains("sampl")) ImageEngine.stop();
          }
        });
    System.out.println("  " + (System.currentTimeMillis() - t) / 1000.0 + "s " + err);
    if (err.isEmpty()) {
      BufferedImage img = new BufferedImage(Images.SIZE, Images.SIZE, BufferedImage.TYPE_INT_RGB);
      img.setRGB(0, 0, Images.SIZE, Images.SIZE, px, 0, Images.SIZE);
      javax.imageio.ImageIO.write(img, "jpg", out);
    }
    return err;
  }

  public static void main(String[] a) throws Exception {
    check(Images.pick(false) == Images.STANDARD && Images.pick(true) == Images.ADULT, "model selection");
    check(Images.refuse("a red fox in the snow", false).isEmpty(), "ordinary prompt");
    check(Images.refuse("kids playing in a park", false).isEmpty(), "ordinary prompt with children");
    check(!Images.refuse("a nude person", false).isEmpty(), "adult prompt refused by default");
    check(!Images.refuse("  ", false).isEmpty(), "empty prompt refused");
    check(Images.refuse("a woman in a red dress on the beach at sunset", true).isEmpty(), "adult mode prompt");
    check(Images.prepare("a woman on the beach", true).startsWith("mature adult"), "adult framing added");
    check(Images.prepare("lying on the bed", true).startsWith("mature adult"), "framing without a named subject");
    check(Images.prepare("a beach at sunset", true).equals("a beach at sunset"), "scenery left alone");
    for (String p : new String[] {"a teen on the beach", "a young woman", "a schoolgirl", "a 15 year old",
        "a celebrity on the beach", "my neighbor", "Jane Example", "a woman like example", "a wоman", "(woman:2)"})
      check(!Images.refuse(p, true).isEmpty(), "refused in adult mode: " + p);
    check(!Images.prepare("<image:/etc/passwd>", false).contains("<"), "markup removed");

    if (a.length > 2) {
      File dir = new File(a[2]);
      dir.mkdirs();
      check(Net.sha256(new File(a[0])).equals(Images.STANDARD.sha256), "standard model checksum");
      check(Net.sha256(new File(a[1])).equals(Images.ADULT.sha256), "adult model checksum");
      ImageEngine.init();
      check(!draw(Images.STANDARD, "/nonexistent.gguf", "a fox", new File(dir, "x.jpg"), false).isEmpty(),
          "missing model fails cleanly");
      check(draw(Images.STANDARD, a[0], "a red fox sitting in a snowy forest, golden light", new File(dir, "fox.jpg"),
          false).isEmpty(), "standard image");
      check(draw(Images.ADULT, a[1], "a beach at sunset", new File(dir, "x.jpg"), true).equals("Stopped."), "stop");
      check(draw(Images.ADULT, a[1], "a beach at sunset, oil painting", new File(dir, "beach.jpg"), false).isEmpty(),
          "second model image");
    }
    System.exit(bad == 0 ? 0 : 1);
  }
}
