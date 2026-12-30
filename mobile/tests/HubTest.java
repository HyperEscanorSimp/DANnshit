package app.dan.mobile;

import java.util.Arrays;
import java.util.List;

/** Usage: HubTest [live] also queries Hugging Face. */
public class HubTest {
  static int bad;

  static void check(boolean ok, String what) {
    System.out.println((ok ? "ok   " : "FAIL ") + what);
    if (!ok) bad++;
  }

  static Hub.Entry e(String p, long mb) {
    return new Hub.Entry(p, mb * 1000000L, "");
  }

  public static void main(String[] a) throws Exception {
    check(Hub.parse("unsloth/Qwen3-0.6B-GGUF")[0].equals("unsloth/Qwen3-0.6B-GGUF"), "owner/repo");
    check(Hub.parse("https://huggingface.co/a/b/tree/main")[0].equals("a/b"), "repo link");
    check(Hub.parse("hf.co/a/b")[0].equals("a/b"), "short link");
    check(Hub.parse("https://huggingface.co/a/b/blob/main/x/m%20q4.gguf?download=true")[1].equals("x/m q4.gguf"), "file link");
    check(Hub.parse("nonsense") == null && Hub.parse("../x") == null && Hub.parse("https://evil.com/a/b") == null, "bad input refused");
    check(Hub.url("a/b", "", "m q4.gguf").equals("https://huggingface.co/a/b/resolve/main/m%20q4.gguf"), "url encoded");
    check(Hub.localName("../../x y.GGUF").equals("x_y.gguf"), "safe local name");
    check(Hub.notChat("a/b", "text-to-image", "", "", "") && Hub.notChat("concedo/sdxs-512", "", "", "", "")
        && Hub.notChat("a/b", "", "", "flux", ""), "image models refused");
    check(!Hub.notChat("unsloth/gemma-3-4b-it-GGUF", "image-text-to-text", "transformers", "gemma3", "gguf"), "chat model allowed");
    check(!Hub.usable(e("mmproj-F16.gguf", 100)) && !Hub.usable(e("m-00001-of-00002.gguf", 100)) && Hub.usable(e("m.gguf", 100)), "side files skipped");
    List<Hub.Entry> f = Arrays.asList(e("m-Q2_K.gguf", 1000), e("m-Q4_K_M.gguf", 2000), e("m-Q8_0.gguf", 3500));
    long gb = 1000000000L;
    check(Hub.best(f, 12 * gb, 50 * gb) == 1, "prefers Q4_K_M");
    check(Hub.best(f, 12 * gb, 2 * gb) == 0, "respects free storage");
    check(Hub.best(f, 4 * gb, 50 * gb) == 0, "respects memory");
    check(Hub.best(f, gb, 50 * gb) == -1, "nothing fits");
    check(Images.character("woman with red hair", "on the beach", true).equals("woman with red hair, on the beach"), "appearance reused");
    check(!Images.refuse(Images.character("Jane Example", "", true), true).isEmpty(), "adult allowlist applies to characters");
    if (a.length > 0) check(Hub.fetch("unsloth/Qwen3-0.6B-GGUF").contains("\"siblings\""), "live lookup");
    System.exit(bad == 0 ? 0 : 1);
  }
}
