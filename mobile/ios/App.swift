import Security
import SwiftUI
import UIKit
import WebKit

@main
struct DANApp: App {
  var body: some Scene {
    WindowGroup {
      Shell().background(Color.black.ignoresSafeArea()).preferredColorScheme(.dark)
    }
  }
}

struct Shell: UIViewControllerRepresentable {
  func makeUIViewController(context: Context) -> ShellController { ShellController() }
  func updateUIViewController(_ controller: ShellController, context: Context) {}
}

final class ShellController: UIViewController, WKScriptMessageHandler, WKNavigationDelegate {
  private var web: WKWebView!
  private let engine = Engine()
  private var download: ModelDownload?
  private let defaults = UserDefaults.standard
  private let model: URL = {
    let dir = FileManager.default.urls(for: .applicationSupportDirectory, in: .userDomainMask)[0]
    try? FileManager.default.createDirectory(at: dir, withIntermediateDirectories: true)
    return dir.appendingPathComponent("model.gguf")
  }()

  override func loadView() {
    let config = WKWebViewConfiguration()
    config.websiteDataStore = .nonPersistent()
    config.userContentController.add(self, name: "dan")
    web = WKWebView(frame: .zero, configuration: config)
    web.navigationDelegate = self
    web.isOpaque = false
    web.backgroundColor = .black
    web.scrollView.backgroundColor = .black
    web.scrollView.bounces = false
    web.scrollView.contentInsetAdjustmentBehavior = .never
    view = web

    let page = Bundle.main.url(forResource: "index", withExtension: "html")
      .flatMap { try? String(contentsOf: $0, encoding: .utf8) } ?? ""
    web.loadHTMLString(page, baseURL: URL(string: "https://dan.invalid/"))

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

  func webView(
    _ webView: WKWebView, decidePolicyFor action: WKNavigationAction,
    decisionHandler: @escaping (WKNavigationActionPolicy) -> Void
  ) {
    decisionHandler(action.request.url?.host == "dan.invalid" && action.navigationType == .other ? .allow : .cancel)
  }

  func webViewWebContentProcessDidTerminate(_ webView: WKWebView) {
    engine.stop()
    download?.cancel()
    let page = Bundle.main.url(forResource: "index", withExtension: "html")
      .flatMap { try? String(contentsOf: $0, encoding: .utf8) } ?? ""
    webView.loadHTMLString(page, baseURL: URL(string: "https://dan.invalid/"))
  }

  private func js(_ fn: String, _ object: [String: Any]) {
    guard let data = try? JSONSerialization.data(withJSONObject: object) else { return }
    let code = "window.\(fn)&&\(fn)(\(String(decoding: data, as: UTF8.self)))"
    DispatchQueue.main.async { [weak self] in self?.web.evaluateJavaScript(code, completionHandler: nil) }
  }

  private func event(_ type: String, _ fields: [String: Any] = [:]) {
    var e = fields
    e["type"] = type
    js("danEvent", e)
  }

  private func reply(_ id: Int, _ data: [String: Any] = [:]) { js("danReply", ["id": id, "data": data]) }

  private func fail(_ id: Int, _ error: Error) {
    js("danReply", ["id": id, "error": (error as? Failure)?.message ?? "Something went wrong."])
  }

  private func run(_ id: Int, _ work: @escaping @MainActor () async throws -> [String: Any]) {
    Task { @MainActor in
      do { reply(id, try await work()) } catch { fail(id, error) }
    }
  }

  func userContentController(_ controller: WKUserContentController, didReceive message: WKScriptMessage) {
    guard message.frameInfo.isMainFrame, let text = message.body as? String,
      let m = (try? JSONSerialization.jsonObject(with: Data(text.utf8))) as? [String: Any],
      let id = m["id"] as? Int, let op = m["op"] as? String
    else { return }
    func s(_ k: String) -> String { m[k] as? String ?? "" }

    switch op {
    case "init":
      // Keychain items outlive the app, so drop one left by an earlier install.
      if defaults.string(forKey: "state") == nil { Keychain.write("") }
      reply(id, [
        "state": defaults.string(forKey: "state") ?? "",
        "token": Keychain.read(),
        "model": FileManager.default.fileExists(atPath: model.path),
      ])
    case "save":
      defaults.set(s("state"), forKey: "state")
      reply(id)
    case "token":
      Keychain.write(s("token"))
      reply(id)
    case "http":
      let (base, path, token, body) = (s("base"), s("path"), s("token"), s("body"))
      run(id) {
        let (status, text) = try await Net.request(base: base, path: path, token: token, body: body)
        return ["status": status, "body": text]
      }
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
    case "load":
      run(id) {
        try await self.engine.load(self.model.path)
        return [:]
      }
    case "chat":
      let turns = m["turns"] as? [String] ?? []
      engine.resetStop()
      run(id) {
        try await self.engine.chat(turns) { [weak self] piece in self?.event("piece", ["text": piece]) }
        return [:]
      }
    case "stop":
      engine.stop()
      reply(id)
    case "removeModel":
      run(id) {
        await self.engine.unload()
        try? FileManager.default.removeItem(at: self.model)
        return [:]
      }
    default:
      fail(id, Failure("Unknown request."))
    }
  }
}

/// The session token lives in the Keychain on this device only.
enum Keychain {
  private static let query: [String: Any] = [
    kSecClass as String: kSecClassGenericPassword,
    kSecAttrService as String: "app.dan.mobile",
    kSecAttrAccount as String: "session",
  ]

  static func write(_ token: String) {
    SecItemDelete(query as CFDictionary)
    if token.isEmpty { return }
    var item = query
    item[kSecValueData as String] = Data(token.utf8)
    item[kSecAttrAccessible as String] = kSecAttrAccessibleWhenUnlockedThisDeviceOnly
    SecItemAdd(item as CFDictionary, nil)
  }

  static func read() -> String {
    var q = query
    q[kSecReturnData as String] = true
    q[kSecMatchLimit as String] = kSecMatchLimitOne
    var out: CFTypeRef?
    guard SecItemCopyMatching(q as CFDictionary, &out) == errSecSuccess, let data = out as? Data else { return "" }
    return String(decoding: data, as: UTF8.self)
  }
}
