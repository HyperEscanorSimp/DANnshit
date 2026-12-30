package app.dan.mobile;

import java.io.File;

/**
 * Test for Net: the address and link rules (offline) and, against a running DAN desktop app,
 * the login, state, send and logout calls, plus optionally model download and cancellation.
 *
 * <p>Usage: NetTest http://127.0.0.1:port key [model-url]. The desktop app must be running with
 * "/remote local"; key is its access key. The first group of checks needs no network. With
 * the optional model-url (an https link to a small .gguf) it also tests cancelling a download
 * and a full download. The exit status is 0 when every check passes and 1 otherwise.
 */
public class NetTest {
  // Number of failed checks; decides the exit status.
  static int bad;

  /** Prints "ok" or "FAIL" with a description and counts failures. */
  static void check(boolean ok, String what) {
    System.out.println((ok ? "ok   " : "FAIL ") + what);
    if (!ok) bad++;
  }

  public static void main(String[] a) throws Exception {
    // Net.allowed: cleartext HTTP only to Tailscale (100.64.0.0/10, *.ts.net, bare machine
    // names) or this device; HTTPS to anywhere.
    check(Net.allowed("http://100.64.0.1:8765"), "Tailscale address");
    check(Net.allowed("http://desk.tail1.ts.net:8765"), "MagicDNS address");
    check(Net.allowed("http://desk:8765"), "bare machine name");
    check(Net.allowed("https://example.com:443"), "HTTPS address");
    check(!Net.allowed("http://192.168.1.5:8765"), "plain HTTP on the LAN is refused");
    // 100.128.0.0 is just above Tailscale's range, which ends at 100.127.255.255.
    check(!Net.allowed("http://100.128.0.1:8765"), "address outside Tailscale is refused");
    check(!Net.allowed("http://example.com:8765"), "plain HTTP on the internet is refused");
    check(!Net.allowed("http://user@100.64.0.1:8765"), "credentials in the address are refused");
    // 2130706433 is 127.0.0.1 written as one number, a classic way to disguise an address.
    check(!Net.allowed("http://2130706433:8765"), "numeric host is refused");
    check(!Net.knownPath("/api/other", true), "unknown path is refused");
    check(Net.modelLink("https://huggingface.co/x/y/resolve/main/m.gguf"), "model link");
    check(!Net.modelLink("http://huggingface.co/m.gguf"), "plain HTTP model link is refused");

    // From here on a real DAN server is needed: a[0] is its address and a[1] its key.
    String base = a[0];
    // A wrong key must give 401 and the server's "Wrong key" message.
    Net.Reply r = Net.request(base, "/api/login", "", "{\"key\":\"wrong\"}");
    check(r.status == 401 && r.body.contains("Wrong key"), "wrong key is refused");
    r = Net.request(base, "/api/login", "", "{\"key\":\"" + a[1] + "\"}");
    check(r.status == 200, "login");
    // Pull the session token (hex digits) out of the JSON reply with a regular expression.
    String tok = r.body.replaceAll(".*\"session\":\"([0-9a-f]+)\".*", "$1");
    r = Net.request(base, "/api/state", tok, "");
    check(r.status == 200 && r.body.contains("messages"), "state");
    // The emoji is written as a UTF-16 surrogate pair, to check that non-ASCII text survives.
    r = Net.request(base, "/api/send", tok, "{\"text\":\"hello \uD83D\uDE00\"}");
    check(r.status == 200 && r.body.contains("queued"), "send");
    r = Net.request(base, "/api/logout", tok, "{}");
    check(r.status == 200, "logout");
    // After logout the old token must no longer work.
    r = Net.request(base, "/api/state", tok, "");
    check(r.status == 401, "signed-out session is refused");

    // Optional download tests, run only when a model URL is given as the third argument.
    if (a.length > 2) {
      File dir = java.nio.file.Files.createTempDirectory("dan").toFile();
      File dest = new File(dir, "model.gguf");
      Net net = new Net();
      net.beginDownload();
      try {
        // Cancel from inside the first progress callback; the download must stop with the
        // "Download cancelled." message and leave neither a finished file nor a .part file.
        net.download(a[2], dest, (d, t) -> net.cancelDownload());
        check(false, "cancel");
      } catch (java.io.IOException e) {
        check(e.getMessage().equals("Download cancelled.") && !dest.exists(), "cancelled download leaves nothing");
      }
      // Clear the cancellation, then a normal download must complete.
      net.beginDownload();
      net.download(a[2], dest, (d, t) -> {});
      check(dest.length() > 1000, "model download");
      dest.delete();
      dir.delete();
    }
    System.exit(bad == 0 ? 0 : 1);
  }
}
