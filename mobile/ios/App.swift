// iOS app shell: a SwiftUI app whose only screen is a WKWebView showing the bundled
// mobile/ui/index.html. The page talks to native code through a tiny JSON bridge:
//   page -> native: webkit.messageHandlers.dan.postMessage('{"id":N,"op":"...",...}')
//   native -> page: window.danReply({id, data|error}) for answers and window.danEvent({type,...})
//                   for pushed events (download progress, streamed reply text, hidden/shown).
// Native capabilities exposed this way: saved UI state (UserDefaults), the desktop session
// token (Keychain), HTTP to the desktop DAN (Net), model download (ModelDownload) and the
// on-device chat engine (Engine, wrapping the C API in engine/dan_engine.h).
import Security
import SwiftUI
import UIKit
import WebKit

// App entry point: one full-screen window, forced dark mode, black behind the web view so
// there is no white flash while the page loads.
@main
struct DANApp: App {
  var body: some Scene {
    WindowGroup {
      Shell().background(Color.black.ignoresSafeArea()).preferredColorScheme(.dark)
    }
  }
}

// SwiftUI wrapper that hosts the UIKit ShellController (which owns the web view).
struct Shell: UIViewControllerRepresentable {
  func makeUIViewController(context: Context) -> ShellController { ShellController() }
  func updateUIViewController(_ controller: ShellController, context: Context) {}
}

// Owns the web view and implements the native side of the bridge. As the script message
// handler it receives the page's requests; as navigation delegate it locks the page down.
final class ShellController: UIViewController, WKScriptMessageHandler, WKNavigationDelegate {
  private var web: WKWebView!
  private let engine = Engine()
  // The model download in progress, if any (kept so it can be cancelled).
  private var download: ModelDownload?
  private let defaults = UserDefaults.standard
  // Where the single on-device chat model lives (Application Support, created on first use).
  private let model: URL = {
    let dir = FileManager.default.urls(for: .applicationSupportDirectory, in: .userDomainMask)[0]
    try? FileManager.default.createDirectory(at: dir, withIntermediateDirectories: true)
    return dir.appendingPathComponent("model.gguf")
  }()

  // Builds the web view and loads the page. The page is read from the app bundle and loaded as a
  // string with a fake https://dan.invalid/ base URL, so it has a stable origin but can never be
  // fetched from a real server.
  override func loadView() {
    let config = WKWebViewConfiguration()
    // Nothing the page stores (cookies, localStorage) is written to disk; persistent state goes
    // through the native "save" request instead.
    config.websiteDataStore = .nonPersistent()
    // Registers the bridge: page-side messageHandlers.dan.postMessage reaches this controller.
    config.userContentController.add(self, name: "dan")
    web = WKWebView(frame: .zero, configuration: config)
    web.navigationDelegate = self
    // Black everywhere and no overscroll bounce, so the page feels like a native screen
    // and the page's own layout handles the safe areas.
    web.isOpaque = false
    web.backgroundColor = .black
    web.scrollView.backgroundColor = .black
    web.scrollView.bounces = false
    web.scrollView.contentInsetAdjustmentBehavior = .never
    view = web

    let page = Bundle.main.url(forResource: "index", withExtension: "html")
      .flatMap { try? String(contentsOf: $0, encoding: .utf8) } ?? ""
    web.loadHTMLString(page, baseURL: URL(string: "https://dan.invalid/"))

    // Tell the page when the app leaves/returns to the foreground (it pauses polling), and stop
    // any running generation when backgrounded because iOS suspends background CPU work.
    let center = NotificationCenter.default
    center.addObserver(forName: UIApplication.didEnterBackgroundNotification, object: nil, queue: .main) {
      [weak self] _ in
      self?.event("hidden")
      self?.engine.stop()
    }
    center.addObserver(forName: UIApplication.willEnterForegroundNotification, object: nil, queue: .main) {
      [weak self] _ in self?.event("shown")
    }
  }

  // Navigation lockdown: only the initial load of our own fake origin (navigation type .other)
  // is allowed. Link taps, redirects and anything else are cancelled, so the page cannot leave.
  func webView(
    _ webView: WKWebView, decidePolicyFor action: WKNavigationAction,
    decisionHandler: @escaping (WKNavigationActionPolicy) -> Void
  ) {
    decisionHandler(action.request.url?.host == "dan.invalid" && action.navigationType == .other ? .allow : .cancel)
  }

  // iOS may kill the web content process under memory pressure (the model is also in RAM).
  // Stop native work that targets the dead page and reload the page from the bundle.
  func webViewWebContentProcessDidTerminate(_ webView: WKWebView) {
    engine.stop()
    download?.cancel()
    let page = Bundle.main.url(forResource: "index", withExtension: "html")
      .flatMap { try? String(contentsOf: $0, encoding: .utf8) } ?? ""
    webView.loadHTMLString(page, baseURL: URL(string: "https://dan.invalid/"))
  }

  // Calls a global JavaScript function in the page with a JSON object argument. The page
  // functions are checked first (`window.fn&&fn(...)`) so calls before the page is ready are
  // harmless. JSON serialization avoids any string-escaping injection into the script.
  // Always dispatched to the main thread, as WebKit requires.
  private func js(_ fn: String, _ object: [String: Any]) {
    guard let data = try? JSONSerialization.data(withJSONObject: object) else { return }
    let code = "window.\(fn)&&\(fn)(\(String(decoding: data, as: UTF8.self)))"
    DispatchQueue.main.async { [weak self] in self?.web.evaluateJavaScript(code, completionHandler: nil) }
  }

  // Pushes an unsolicited event to the page (handled by window.danEvent).
  private func event(_ type: String, _ fields: [String: Any] = [:]) {
    var e = fields
    e["type"] = type
    js("danEvent", e)
  }

  // Answers request `id` successfully with optional data.
  private func reply(_ id: Int, _ data: [String: Any] = [:]) { js("danReply", ["id": id, "data": data]) }

  // Answers request `id` with an error. Only our own Failure messages (written to be shown to
  // users) are passed on; any other error becomes a generic message so internals do not leak.
  private func fail(_ id: Int, _ error: Error) {
    js("danReply", ["id": id, "error": (error as? Failure)?.message ?? "Something went wrong."])
  }

  // Runs asynchronous work for request `id` on the main actor and sends the result or error back.
  private func run(_ id: Int, _ work: @escaping @MainActor () async throws -> [String: Any]) {
    Task { @MainActor in
      do { reply(id, try await work()) } catch { fail(id, error) }
    }
  }

  // The bridge's request dispatcher. Each message is a JSON string with an integer `id` (echoed
  // in the reply) and an `op` name. Messages from subframes or with a malformed shape are
  // ignored, so only the main page can drive native code.
  func userContentController(_ controller: WKUserContentController, didReceive message: WKScriptMessage) {
    guard message.frameInfo.isMainFrame, let text = message.body as? String,
      let m = (try? JSONSerialization.jsonObject(with: Data(text.utf8))) as? [String: Any],
      let id = m["id"] as? Int, let op = m["op"] as? String
    else { return }
    // Reads a string field from the request, "" when missing or not a string.
    func s(_ k: String) -> String { m[k] as? String ?? "" }

    switch op {
    // Startup: gives the page its saved state, the stored desktop token, and whether a model file exists.
    case "init":
      // Keychain items outlive the app, so drop one left by an earlier install.
      // (UserDefaults is wiped on uninstall, so a missing "state" means a fresh install.)
      if defaults.string(forKey: "state") == nil { Keychain.write("") }
      reply(id, [
        "state": defaults.string(forKey: "state") ?? "",
        "token": Keychain.read(),
        "model": FileManager.default.fileExists(atPath: model.path),
      ])
    // Persists the page's settings/history blob.
    case "save":
      defaults.set(s("state"), forKey: "state")
      reply(id)
    // Stores (or clears, when empty) the desktop session token in the Keychain.
    case "token":
      Keychain.write(s("token"))
      reply(id)
    // Proxies an HTTP request to the desktop DAN; Net enforces the allowed addresses and paths.
    case "http":
      let (base, path, token, body) = (s("base"), s("path"), s("token"), s("body"))
      run(id) {
        let (status, text) = try await Net.request(base: base, path: path, token: token, body: body)
        return ["status": status, "body": text]
      }
    // Downloads the model from an https .gguf link, reporting throttled "progress" events. The
    // screen is kept awake during the download and the handle is cleared when it ends.
    case "download":
      let link = s("url")
      let d = ModelDownload(dest: model) { [weak self] done, total in
        self?.event("progress", ["done": done, "total": total])
      }
      download = d
      UIApplication.shared.isIdleTimerDisabled = true
      run(id) {
        defer {
          UIApplication.shared.isIdleTimerDisabled = false
          self.download = nil
        }
        try await d.run(link)
        return [:]
      }
    case "cancelDownload":
      download?.cancel()
      reply(id)
    // Loads the downloaded model into the engine (slow; runs on the engine's serial queue).
    case "load":
      run(id) {
        try await self.engine.load(self.model.path)
        return [:]
      }
    // Runs one chat turn; the reply text streams back as "piece" events and the request itself
    // completes when generation ends. The stop flag is cleared first so an old stop cannot cancel it.
    case "chat":
      let turns = m["turns"] as? [String] ?? []
      engine.resetStop()
      run(id) {
        try await self.engine.chat(turns) { [weak self] piece in self?.event("piece", ["text": piece]) }
        return [:]
      }
    // Interrupts a running chat (callable at any time; the engine's stop is thread-safe).
    case "stop":
      engine.stop()
      reply(id)
    // Unloads the model from memory and deletes the file.
    case "removeModel":
      run(id) {
        await self.engine.unload()
        try? FileManager.default.removeItem(at: self.model)
        return [:]
      }
    // Operations that exist only in the Android shell (images, roleplay, model lists...) land here.
    default:
      fail(id, Failure("Unknown request."))
    }
  }
}

/// The session token lives in the Keychain on this device only.
enum Keychain {
  // Identifies the single item: a generic password under service "app.dan.mobile", account "session".
  private static let query: [String: Any] = [
    kSecClass as String: kSecClassGenericPassword,
    kSecAttrService as String: "app.dan.mobile",
    kSecAttrAccount as String: "session",
  ]

  // Replaces the stored token (delete then add); an empty token just deletes it. The
  // "ThisDeviceOnly" accessibility keeps it out of backups and device migrations and
  // available only while unlocked.
  static func write(_ token: String) {
    SecItemDelete(query as CFDictionary)
    if token.isEmpty { return }
    var item = query
    item[kSecValueData as String] = Data(token.utf8)
    item[kSecAttrAccessible as String] = kSecAttrAccessibleWhenUnlockedThisDeviceOnly
    SecItemAdd(item as CFDictionary, nil)
  }

  // Returns the stored token, or "" when there is none.
  static func read() -> String {
    var q = query
    q[kSecReturnData as String] = true
    q[kSecMatchLimit as String] = kSecMatchLimitOne
    var out: CFTypeRef?
    guard SecItemCopyMatching(q as CFDictionary, &out) == errSecSuccess, let data = out as? Data else { return "" }
    return String(decoding: data, as: UTF8.self)
  }
}
