import Foundation
#if canImport(FoundationNetworking)
import FoundationNetworking
#endif

struct Failure: Error {
  let message: String
  init(_ message: String) { self.message = message }
}

/// Network access for the DAN app.
enum Net {
  static let maxModel: Int64 = 4 << 30

  private static func matches(_ s: String, _ pattern: String) -> Bool {
    s.range(of: "^(" + pattern + ")$", options: .regularExpression) != nil
  }

  /// Plain HTTP is allowed only over Tailscale or this device; anything else needs HTTPS.
  static func allowed(_ base: String) -> Bool {
    guard let u = URLComponents(string: base), let scheme = u.scheme, var host = u.host, !host.isEmpty,
      u.user == nil, u.password == nil, u.query == nil, u.fragment == nil, u.path.isEmpty
    else { return false }
    if scheme == "https" { return true }
    if scheme != "http" { return false }
    host = host.lowercased()
    if host == "localhost" || host == "127.0.0.1" || host.hasSuffix(".ts.net") { return true }
    if matches(host, "[0-9]+\\.[0-9]+\\.[0-9]+\\.[0-9]+") {
      let parts = host.split(separator: ".").map { $0.count <= 3 ? Int($0) ?? 256 : 256 }
      guard parts.allSatisfy({ $0 <= 255 }) else { return false }
      return parts[0] == 100 && (64...127).contains(parts[1])
    }
    // A bare MagicDNS machine name.
    return matches(host, "[a-z0-9]([a-z0-9-]*[a-z0-9])?") && !matches(host, "[0-9]+") && !host.hasPrefix("0x")
  }

  static func knownPath(_ path: String, post: Bool) -> Bool {
    post ? ["/api/login", "/api/logout", "/api/send", "/api/confirm"].contains(path) : path == "/api/state"
  }

  static func modelLink(_ link: String) -> URL? {
    guard let u = URLComponents(string: link), u.scheme?.lowercased() == "https", let host = u.host, !host.isEmpty,
      u.path.lowercased().hasSuffix(".gguf")
    else { return nil }
    return u.url
  }

  private final class NoRedirect: NSObject, URLSessionTaskDelegate {
    func urlSession(
      _ session: URLSession, task: URLSessionTask, willPerformHTTPRedirection response: HTTPURLResponse,
      newRequest request: URLRequest, completionHandler: @escaping (URLRequest?) -> Void
    ) {
      completionHandler(nil)
    }
  }

  private static let session: URLSession = {
    let c = URLSessionConfiguration.ephemeral
    c.timeoutIntervalForRequest = 15
    c.timeoutIntervalForResource = 20
    c.requestCachePolicy = .reloadIgnoringLocalCacheData
    c.urlCache = nil
    c.httpCookieStorage = nil
    return URLSession(configuration: c, delegate: NoRedirect(), delegateQueue: nil)
  }()

  static func request(base: String, path: String, token: String, body: String) async throws -> (Int, String) {
    guard allowed(base), let url = URL(string: base + path) else {
      throw Failure("Use the Tailscale address DAN shows, like 100.64.0.1:8765.")
    }
    let post = !body.isEmpty
    guard knownPath(path, post: post) else { throw Failure("Bad request.") }
    var r = URLRequest(url: url)
    r.setValue("close", forHTTPHeaderField: "Connection")
    if !token.isEmpty { r.setValue("Bearer " + token, forHTTPHeaderField: "Authorization") }
    if post {
      r.httpMethod = "POST"
      r.setValue("application/json", forHTTPHeaderField: "Content-Type")
      r.httpBody = Data(body.utf8)
    }
    return try await withCheckedThrowingContinuation { done in
      session.dataTask(with: r) { data, response, error in
        guard error == nil, let http = response as? HTTPURLResponse else {
          done.resume(throwing: Failure("Cannot reach DAN. Check that Tailscale is on and DAN is running."))
          return
        }
        let bytes = data ?? Data()
        if bytes.count > 8 << 20 {
          done.resume(throwing: Failure("DAN's reply was too large."))
          return
        }
        done.resume(returning: (http.statusCode, String(decoding: bytes, as: UTF8.self)))
      }.resume()
    }
  }
}

/// Downloads one GGUF model, following HTTPS redirects only.
final class ModelDownload: NSObject, URLSessionDownloadDelegate, @unchecked Sendable {
  private let dest: URL
  private let progress: (Int64, Int64) -> Void
  private let lock = NSLock()
  private var task: URLSessionDownloadTask?
  private var cancelled = false
  private var problem: String?
  private var saved = false
  private var finish: CheckedContinuation<Void, Error>?
  private var shown = Date.distantPast

  init(dest: URL, progress: @escaping (Int64, Int64) -> Void) {
    self.dest = dest
    self.progress = progress
  }

  func run(_ link: String) async throws {
    guard let url = Net.modelLink(link) else { throw Failure("Use an https:// link to a .gguf file.") }
    let c = URLSessionConfiguration.ephemeral
    c.timeoutIntervalForRequest = 30
    c.timeoutIntervalForResource = 6 * 3600
    let queue = OperationQueue()
    queue.maxConcurrentOperationCount = 1
    let session = URLSession(configuration: c, delegate: self, delegateQueue: queue)
    defer { session.finishTasksAndInvalidate() }
    try await withCheckedThrowingContinuation { (done: CheckedContinuation<Void, Error>) in
      finish = done
      let t = session.downloadTask(with: url)
      lock.lock()
      task = t
      let stop = cancelled
      lock.unlock()
      t.resume()
      if stop { t.cancel() }
    }
  }

  func cancel() {
    lock.lock()
    cancelled = true
    let t = task
    lock.unlock()
    t?.cancel()
  }

  func urlSession(
    _ session: URLSession, task: URLSessionTask, willPerformHTTPRedirection response: HTTPURLResponse,
    newRequest request: URLRequest, completionHandler: @escaping (URLRequest?) -> Void
  ) {
    if request.url?.scheme?.lowercased() == "https" {
      completionHandler(request)
    } else {
      problem = "The download left HTTPS."
      completionHandler(nil)
      task.cancel()
    }
  }

  func urlSession(
    _ session: URLSession, downloadTask: URLSessionDownloadTask, didWriteData bytesWritten: Int64,
    totalBytesWritten: Int64, totalBytesExpectedToWrite: Int64
  ) {
    if totalBytesWritten > Net.maxModel || totalBytesExpectedToWrite > Net.maxModel {
      problem = "That model is too large for a phone."
      downloadTask.cancel()
      return
    }
    if Date().timeIntervalSince(shown) > 0.25 {
      shown = Date()
      progress(totalBytesWritten, totalBytesExpectedToWrite)
    }
  }

  func urlSession(_ session: URLSession, downloadTask: URLSessionDownloadTask, didFinishDownloadingTo location: URL) {
    lock.lock()
    let stopped = cancelled
    lock.unlock()
    if stopped { return }
    let status = (downloadTask.response as? HTTPURLResponse)?.statusCode ?? 0
    guard status == 200 else {
      problem = "Download failed (HTTP \(status))."
      return
    }
    do {
      let h = try FileHandle(forReadingFrom: location)
      let head = h.readData(ofLength: 4)
      try? h.close()
      guard head == Data("GGUF".utf8) else {
        problem = "That file is not a GGUF model."
        return
      }
      let fm = FileManager.default
      try? fm.removeItem(at: dest)
      try fm.moveItem(at: location, to: dest)
      saved = true
      #if os(iOS)
        var d = dest
        var v = URLResourceValues()
        v.isExcludedFromBackup = true
        try? d.setResourceValues(v)
      #endif
    } catch {
      problem = "Could not save the model."
    }
  }

  func urlSession(_ session: URLSession, task: URLSessionTask, didCompleteWithError error: Error?) {
    lock.lock()
    let stopped = cancelled
    lock.unlock()
    let done = finish
    finish = nil
    if saved {
      done?.resume()
    } else if let problem {
      done?.resume(throwing: Failure(problem))
    } else if stopped {
      done?.resume(throwing: Failure("Download cancelled."))
    } else if let error {
      done?.resume(throwing: Failure("Download failed: " + error.localizedDescription))
    } else {
      done?.resume()
    }
  }
}
