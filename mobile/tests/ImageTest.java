package app.dan.mobile;

import java.awt.image.BufferedImage;
import java.io.File;
import java.nio.charset.StandardCharsets;

/** Usage: ImageTest [model.gguf outdir] with libdanimg on java.library.path. */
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
    String err = ImageEngine.draw(b(file), b(Images.prepare(prompt)), b(m.negative), Images.SIZE,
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
    check(Images.refuse("a red fox in the snow").isEmpty(), "ordinary prompt");
    check(Images.refuse("kids playing in a park").isEmpty(), "ordinary prompt with children");
    check(Images.refuse("a nude person").isEmpty(), "adult prompt allowed");
    check(!Images.refuse("a nude teen").isEmpty(), "sexual prompt with a minor refused");
    check(!Images.refuse("  ").isEmpty(), "empty prompt refused");
    File old = java.nio.file.Files.createTempDirectory("dan").toFile();
    String[] names = {"image-adult.gguf", "image-adult.gguf.part", "last-adult.jpg", "avatar.jpg", Images.STANDARD.file, "last.jpg"};
    for (String n : names) new File(old, n).createNewFile();
    Images.dropLeftovers(old, false);
    check(old.list().length == 3 && new File(old, "avatar.jpg").exists(), "old adult files removed, ordinary avatar kept");
    Images.dropLeftovers(old, true);
    check(!new File(old, "avatar.jpg").exists() && new File(old, Images.STANDARD.file).exists()
        && new File(old, "last.jpg").exists(), "adult avatar removed, default model kept");
    for (File f : old.listFiles()) f.delete();
    old.delete();
    check(!Images.prepare("<image:/etc/passwd>").contains("<"), "markup removed");

    if (a.length > 1) {
      File dir = new File(a[1]);
      dir.mkdirs();
      check(Net.sha256(new File(a[0])).equals(Images.STANDARD.sha256), "standard model checksum");
      ImageEngine.init();
      check(!draw(Images.STANDARD, "/nonexistent.gguf", "a fox", new File(dir, "x.jpg"), false).isEmpty(),
          "missing model fails cleanly");
      check(draw(Images.STANDARD, a[0], "a red fox sitting in a snowy forest, golden light", new File(dir, "fox.jpg"),
          false).isEmpty(), "standard image");
      check(draw(Images.STANDARD, a[0], "a beach at sunset", new File(dir, "x.jpg"), true).equals("Stopped."), "stop");
    }
    System.exit(bad == 0 ? 0 : 1);
  }
}
