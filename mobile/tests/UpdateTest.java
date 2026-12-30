package app.dan.mobile;

import java.io.File;
import java.io.IOException;
import java.util.Collections;
import java.util.Set;

/** Usage: UpdateTest [live] also checks the published release. */
public class UpdateTest {
  static int bad;

  static void check(boolean ok, String what) {
    System.out.println((ok ? "ok   " : "FAIL ") + what);
    if (!ok) bad++;
  }

  static boolean rejects(String t) {
    try {
      Update.parse(t);
      return false;
    } catch (IOException e) {
      return true;
    }
  }

  public static void main(String[] a) throws Exception {
    String h = String.join("", Collections.nCopies(64, "a"));
    Update u = Update.parse("5 1.4 " + h + "\n");
    check(u.code == 5 && u.name.equals("1.4") && u.sha256.equals(h), "update info read");
    check(rejects("<html>") && rejects("5 ../x " + h) && rejects("5 1.4 abc"), "bad update info refused");
    Set<String> k = Collections.singleton("k1"), o = Collections.singleton("k2"), none = Collections.emptySet();
    check(Update.refuse("p", 4, k, "p", 5, k).isEmpty(), "genuine update accepted");
    check(!Update.refuse("p", 4, k, "q", 5, k).isEmpty(), "other app refused");
    check(!Update.refuse("p", 4, k, "p", 5, o).isEmpty(), "other key refused");
    check(!Update.refuse("p", 4, none, "p", 5, none).isEmpty(), "unsigned refused");
    check(!Update.refuse("p", 4, k, "p", 4, k).isEmpty(), "same version refused");
    if (a.length > 0) {
      File f = File.createTempFile("dan", ".apk");
      Update live = Update.check();
      live.fetch(f);
      check(f.length() > 1000000, "published update " + live.name + " fetched");
      boolean refused = false;
      try {
        u.fetch(f);
      } catch (IOException e) {
        refused = !f.exists();
      }
      check(refused, "wrong checksum discarded");
    }
    System.exit(bad == 0 ? 0 : 1);
  }
}
