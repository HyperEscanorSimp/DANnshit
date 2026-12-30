package app.dan.mobile;

import java.util.Arrays;
import java.util.List;

/**
 * Desktop-JVM test for the Hugging Face lookup logic (Hub) and the character prompt helpers in
 * Images. Pure Java, with no Android or native code needed, so it runs anywhere.
 *
 * <p>Usage: HubTest [live] also queries Hugging Face. Without the argument it works offline.
 * Compile and run it as shown in mobile/README.md. The exit status is 0 when every check
 * passes and 1 otherwise.
 */
public class HubTest {
  // Number of failed checks; decides the exit status.
  static int bad;

  /** Prints "ok" or "FAIL" with a description and counts failures, so one failure does not hide later ones. */
  static void check(boolean ok, String what) {
    System.out.println((ok ? "ok   " : "FAIL ") + what);
    if (!ok) bad++;
  }

  /** A fake repository file of the given size in megabytes, with no checksum. */
  static Hub.Entry e(String p, long mb) {
    return new Hub.Entry(p, mb * 1000000L, "");
  }

  public static void main(String[] a) throws Exception {
    // Hub.parse: the accepted ways of naming a repo or file, and rejected inputs.
    check(Hub.parse("unsloth/Qwen3-0.6B-GGUF")[0].equals("unsloth/Qwen3-0.6B-GGUF"), "owner/repo");
    check(Hub.parse("https://huggingface.co/a/b/tree/main")[0].equals("a/b"), "repo link");
    check(Hub.parse("hf.co/a/b")[0].equals("a/b"), "short link");
    // %20 in the link must decode to a space in the wanted file name.
    check(Hub.parse("https://huggingface.co/a/b/blob/main/x/m%20q4.gguf?download=true")[1].equals("x/m q4.gguf"), "file link");
    // Not a repo, path traversal, and a different host must all be refused.
    check(Hub.parse("nonsense") == null && Hub.parse("../x") == null && Hub.parse("https://evil.com/a/b") == null, "bad input refused");
    // Hub.url and Hub.localName: percent-encoding and a file name that cannot escape the folder.
    check(Hub.url("a/b", "", "m q4.gguf").equals("https://huggingface.co/a/b/resolve/main/m%20q4.gguf"), "url encoded");
    check(Hub.localName("../../x y.GGUF").equals("x_y.gguf"), "safe local name");
    // Hub.notChat: image generators are recognised by pipeline tag, by name and by architecture.
    check(Hub.notChat("a/b", "text-to-image", "", "", "") && Hub.notChat("concedo/sdxs-512", "", "", "", "")
        && Hub.notChat("a/b", "", "", "flux", ""), "image models refused");
    check(!Hub.notChat("unsloth/gemma-3-4b-it-GGUF", "image-text-to-text", "transformers", "gemma3", "gguf"), "chat model allowed");
    // Hub.usable: a vision projector and one shard of a split model are not standalone models.
    check(!Hub.usable(e("mmproj-F16.gguf", 100)) && !Hub.usable(e("m-00001-of-00002.gguf", 100)) && Hub.usable(e("m.gguf", 100)), "side files skipped");
    // Hub.best with three quantisations (about 1.0, 2.0 and 3.5 GB) under different phone limits.
    List<Hub.Entry> f = Arrays.asList(e("m-Q2_K.gguf", 1000), e("m-Q4_K_M.gguf", 2000), e("m-Q8_0.gguf", 3500));
    long gb = 1000000000L;
    // Plenty of memory and storage: the preferred Q4_K_M (index 1) beats the others.
    check(Hub.best(f, 12 * gb, 50 * gb) == 1, "prefers Q4_K_M");
    // Only 2 GB free (minus the safety margin) leaves just the smallest file.
    check(Hub.best(f, 12 * gb, 2 * gb) == 0, "respects free storage");
    // 4 GB of RAM allows about 1.8 GB, so again only the smallest fits.
    check(Hub.best(f, 4 * gb, 50 * gb) == 0, "respects memory");
    // 1 GB of RAM allows less than the smallest file, so nothing fits: -1.
    check(Hub.best(f, gb, 50 * gb) == -1, "nothing fits");
    // Images.character: the character's look is always the start of the prompt.
    check(Images.character("woman with red hair", "on the beach").equals("woman with red hair, on the beach"), "appearance reused");
    // The minor-safety filter must also apply to prompts built from a character's look text.
    check(!Images.refuse(Images.character("a nude schoolgirl", "")).isEmpty(), "image filter applies to characters");
    // Optional live check, run only when any argument is given; it needs internet access.
    if (a.length > 0) check(Hub.fetch("unsloth/Qwen3-0.6B-GGUF").contains("\"siblings\""), "live lookup");
    System.exit(bad == 0 ? 0 : 1);
  }
}
