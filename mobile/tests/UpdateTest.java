package app.dan.mobile;

import java.io.File;
import java.io.IOException;
import java.util.Collections;
import java.util.Set;

/**
 * Test for Update: reading update.txt, the rules for accepting a downloaded APK, and optionally
 * the real published release.
 *
 * <p>Usage: UpdateTest [live] also checks the published release. Without the argument it works
 * offline. With it, it downloads the real APK (so it needs internet access and some free
 * space) and checks a wrong checksum is discarded. The exit status is 0 when every check passes
 * and 1 otherwise.
 */
public class UpdateTest {
  // Number of failed checks; decides the exit status.
  static int bad;

  /** Prints "ok" or "FAIL" with a description and counts failures. */
  static void check(boolean ok, String what) {
    System.out.println((ok ? "ok   " : "FAIL ") + what);
    if (!ok) bad++;
  }

  /** True if Update.parse rejects this text with the expected IOException. */
  static boolean rejects(String t) {
    try {
      Update.parse(t);
      return false;
    } catch (IOException e) {
      return true;
    }
  }

  public static void main(String[] a) throws Exception {
    // A valid line: version code 5, name 1.4 and a 64-character hex digest, with a trailing newline.
    String h = String.join("", Collections.nCopies(64, "a"));
    Update u = Update.parse("5 1.4 " + h + "\n");
    check(u.code == 5 && u.name.equals("1.4") && u.sha256.equals(h), "update info read");
    // An HTML error page, a name with a path trick and a too-short digest must all be refused.
    check(rejects("<html>") && rejects("5 ../x " + h) && rejects("5 1.4 abc"), "bad update info refused");
    // Update.refuse: k is the installed app's signing key, o is a different key, and none is
    // "could not read the signature". Arguments: package, code, signers, then the downloaded
    // file's package, code and signers.
    Set<String> k = Collections.singleton("k1"), o = Collections.singleton("k2"), none = Collections.emptySet();
    check(Update.refuse("p", 4, k, "p", 5, k).isEmpty(), "genuine update accepted");
    check(!Update.refuse("p", 4, k, "q", 5, k).isEmpty(), "other app refused");
    check(!Update.refuse("p", 4, k, "p", 5, o).isEmpty(), "other key refused");
    check(!Update.refuse("p", 4, none, "p", 5, none).isEmpty(), "unsigned refused");
    check(!Update.refuse("p", 4, k, "p", 4, k).isEmpty(), "same version refused");
    // Live checks, only when any argument is given.
    if (a.length > 0) {
      File f = File.createTempFile("dan", ".apk");
      Update live = Update.check();
      live.fetch(f);
      check(f.length() > 1000000, "published update " + live.name + " fetched");
      boolean refused = false;
      try {
        // u has a made-up digest, so the real APK cannot match it: fetch must throw and delete the file.
        u.fetch(f);
      } catch (IOException e) {
        refused = !f.exists();
      }
      check(refused, "wrong checksum discarded");
    }
    System.exit(bad == 0 ? 0 : 1);
  }
}
