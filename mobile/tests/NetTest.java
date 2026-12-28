package app.dan.mobile;

import java.io.File;

/** Usage: NetTest http://127.0.0.1:port key [model-url] */
public class NetTest {
  static int bad;

  static void check(boolean ok, String what) {
    System.out.println((ok ? "ok   " : "FAIL ") + what);
    if (!ok) bad++;
  }

  public static void main(String[] a) throws Exception {
    check(Net.allowed("http://100.64.0.1:8765"), "Tailscale address");
    check(Net.allowed("http://desk.tail1.ts.net:8765"), "MagicDNS address");
    check(Net.allowed("http://desk:8765"), "bare machine name");
    check(Net.allowed("https://example.com:443"), "HTTPS address");
    check(!Net.allowed("http://192.168.1.5:8765"), "plain HTTP on the LAN is refused");
    check(!Net.allowed("http://100.128.0.1:8765"), "address outside Tailscale is refused");
    check(!Net.allowed("http://example.com:8765"), "plain HTTP on the internet is refused");
    check(!Net.allowed("http://user@100.64.0.1:8765"), "credentials in the address are refused");
    check(!Net.allowed("http://2130706433:8765"), "numeric host is refused");
    check(!Net.knownPath("/api/other", true), "unknown path is refused");
    check(Net.modelLink("https://huggingface.co/x/y/resolve/main/m.gguf"), "model link");
    check(!Net.modelLink("http://huggingface.co/m.gguf"), "plain HTTP model link is refused");

    String base = a[0];
    Net.Reply r = Net.request(base, "/api/login", "", "{\"key\":\"wrong\"}");
    check(r.status == 401 && r.body.contains("Wrong key"), "wrong key is refused");
    r = Net.request(base, "/api/login", "", "{\"key\":\"" + a[1] + "\"}");
    check(r.status == 200, "login");
    String tok = r.body.replaceAll(".*\"session\":\"([0-9a-f]+)\".*", "$1");
    r = Net.request(base, "/api/state", tok, "");
    check(r.status == 200 && r.body.contains("messages"), "state");
    r = Net.request(base, "/api/send", tok, "{\"text\":\"hello \uD83D\uDE00\"}");
    check(r.status == 200 && r.body.contains("queued"), "send");
    r = Net.request(base, "/api/logout", tok, "{}");
    check(r.status == 200, "logout");
    r = Net.request(base, "/api/state", tok, "");
    check(r.status == 401, "signed-out session is refused");

    if (a.length > 2) {
      File dir = java.nio.file.Files.createTempDirectory("dan").toFile();
      File dest = new File(dir, "model.gguf");
      Net net = new Net();
      net.beginDownload();
      try {
        net.download(a[2], dest, (d, t) -> net.cancelDownload());
        check(false, "cancel");
      } catch (java.io.IOException e) {
        check(e.getMessage().equals("Download cancelled.") && !dest.exists(), "cancelled download leaves nothing");
      }
      net.beginDownload();
      net.download(a[2], dest, (d, t) -> {});
      check(dest.length() > 1000, "model download");
      dest.delete();
      dir.delete();
    }
    System.exit(bad == 0 ? 0 : 1);
  }
}
