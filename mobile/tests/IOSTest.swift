// Usage: ios_test http://127.0.0.1:port key model.gguf [model-url]
import Foundation

@main
struct IOSTest {
  static var bad = 0
  static func check(_ ok: Bool, _ what: String) {
    print((ok ? "ok   " : "FAIL ") + what)
    if !ok { bad += 1 }
  }

  static func main() async throws {
    let a = CommandLine.arguments
    check(Net.allowed("http://100.64.0.1:8765"), "Tailscale address")
    check(Net.allowed("http://desk.tail1.ts.net:8765"), "MagicDNS address")
    check(Net.allowed("http://desk:8765"), "bare machine name")
    check(Net.allowed("https://example.com:443"), "HTTPS address")
    check(!Net.allowed("http://192.168.1.5:8765"), "plain HTTP on the LAN is refused")
    check(!Net.allowed("http://100.128.0.1:8765"), "address outside Tailscale is refused")
    check(!Net.allowed("http://example.com:8765"), "plain HTTP on the internet is refused")
    check(!Net.allowed("http://user@100.64.0.1:8765"), "credentials in the address are refused")
    check(!Net.allowed("http://2130706433:8765"), "numeric host is refused")
    check(!Net.knownPath("/api/other", post: true), "unknown path is refused")
    check(Net.modelLink("https://huggingface.co/x/y/resolve/main/m.gguf") != nil, "model link")
    check(Net.modelLink("http://huggingface.co/m.gguf") == nil, "plain HTTP model link is refused")

    let base = a[1]
    func call(_ path: String, _ token: String = "", _ body: String = "") async -> (Int, String) {
      (try? await Net.request(base: base, path: path, token: token, body: body)) ?? (0, "")
    }
    var r = await call("/api/login", "", "{\"key\":\"wrong\"}")
    check(r.0 == 401 && r.1.contains("Wrong key"), "wrong key is refused")
    r = await call("/api/login", "", "{\"key\":\"\(a[2])\"}")
    check(r.0 == 200, "login")
    let token = ((try? JSONSerialization.jsonObject(with: Data(r.1.utf8))) as? [String: Any])?["session"] as? String ?? ""
    r = await call("/api/state", token)
    check(r.0 == 200 && r.1.contains("messages"), "state")
    r = await call("/api/send", token, "{\"text\":\"hello 😀\"}")
    check(r.0 == 200 && r.1.contains("queued"), "send")
    r = await call("/api/logout", token, "{}")
    check(r.0 == 200, "logout")
    r = await call("/api/state", token)
    check(r.0 == 401, "signed-out session is refused")

    let engine = Engine()
    try await engine.load(a[3])
    var reply = ""
    engine.resetStop()
    try await engine.chat(["What is the capital of France? Answer in one word."]) { reply += $0 }
    check(!reply.isEmpty, "engine reply: " + reply)
    await engine.unload()

    if a.count > 4 {
      let dir = FileManager.default.temporaryDirectory.appendingPathComponent(UUID().uuidString)
      try FileManager.default.createDirectory(at: dir, withIntermediateDirectories: true)
      let dest = dir.appendingPathComponent("model.gguf")
      var first: ModelDownload?
      first = ModelDownload(dest: dest) { _, _ in first?.cancel() }
      do {
        try await first!.run(a[4])
        check(false, "cancel")
      } catch {
        check((error as? Failure)?.message == "Download cancelled." && !FileManager.default.fileExists(atPath: dest.path),
          "cancelled download leaves nothing")
      }
      try await ModelDownload(dest: dest) { _, _ in }.run(a[4])
      check(FileManager.default.fileExists(atPath: dest.path), "model download")
      try? FileManager.default.removeItem(at: dir)
    }
    exit(bad == 0 ? 0 : 1)
  }
}
