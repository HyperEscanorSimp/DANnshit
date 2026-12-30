// Networking for the iOS app: (1) talking to the DAN desktop app over Tailscale and (2) downloading
// a GGUF model. Both are deliberately restrictive: addresses, paths and redirects are validated
// so a compromised page or a malicious link cannot make the app contact arbitrary hosts.
import Foundation
#if canImport(FoundationNetworking)
import FoundationNetworking
#endif

// An error whose `message` is safe and meant to be shown to the user (see ShellController.fail).
struct Failure: Error {
  let message: String
  init(_ message: String) { self.message = message }
}

/// Network access for the DAN app.
enum Net {
  // Largest model accepted: 4 GiB, a sanity limit for what a phone can hold and run.
  static let maxModel: Int64 = 4 << 30

  // True if the whole string `s` matches the regular expression `pattern` (anchored both ends).
  private static func matches(_ s: String, _ pattern: String) -> Bool {
    s.range(of: "^(" + pattern + ")$", options: .regularExpression) != nil
  }

  /// Plain HTTP is allowed only over Tailscale or this device; anything else needs HTTPS.
  /// `base` must be just scheme://host[:port]: no credentials, path, query or fragment.
  static func allowed(_ base: String) -> Bool {
    guard let u = URLComponents(string: base), let scheme = u.scheme, var host = u.host, !host.isEmpty,
      u.user == nil, u.password == nil, u.query == nil, u.fragment == nil, u.path.isEmpty
    else { return false }
    if scheme == "https" { return true }
    if scheme != "http" { return false }
    host = host.lowercased()
    // Loopback and Tailscale MagicDNS (*.ts.net) names are trusted for plain HTTP.
    if host == "localhost" || host == "127.0.0.1" || host.hasSuffix(".ts.net") { return true }
    // Dotted IPv4: only Tailscale's CGNAT range 100.64.0.0/10 (100.64 to 100.127). Any part that
    // is not a 1-3 digit number becomes 256 and fails the range check.
    if matches(host, "[0-9]+\\.[0-9]+\\.[0-9]+\\.[0-9]+") {
      let parts = host.split(separator: ".").map { $0.count <= 3 ? Int($0) ?? 256 : 256 }
      guard parts.allSatisfy({ $0 <= 255 }) else { return false }
      return parts[0] == 100 && (64...127).contains(parts[1])
    }
    // A bare MagicDNS machine name.
    // Must look like a hostname, not be all digits and not start with "0x" (numeric/hex IP
    // spellings such as 2130706433 would otherwise resolve to arbitrary addresses).
    return matches(host, "[a-z0-9]([a-z0-9-]*[a-z0-9])?") && !matches(host, "[0-9]+") && !host.hasPrefix("0x")
  }

  // Allowlist of the desktop API endpoints the app may call: POST for login/logout/send/confirm,
  // GET only for state. `post` says whether the request has a body.
  static func knownPath(_ path: String, post: Bool) -> Bool {
    post ? ["/api/login", "/api/logout", "/api/send", "/api/confirm"].contains(path) : path == "/api/state"
  }

  // Validates a model download link: https, has a host, path ends in .gguf. Returns nil otherwise.
  static func modelLink(_ link: String) -> URL? {
    guard let u = URLComponents(string: link), u.scheme?.lowercased() == "https", let host = u.host, !host.isEmpty,
      u.path.lowercased().hasSuffix(".gguf")
    else { return nil }
    return u.url
  }

  // Refuses every redirect for desktop requests, so a response cannot bounce the access token
  // (sent in the Authorization header) to some other host.
  private final class NoRedirect: NSObject, URLSessionTaskDelegate {
    func urlSession(
      _ session: URLSession, task: URLSessionTask, willPerformHTTPRedirection response: HTTPURLResponse,
      newRequest request: URLRequest, completionHandler: @escaping (URLRequest?) -> Void
    ) {
      completionHandler(nil)
    }
  }

  // Shared session for desktop calls: ephemeral (nothing written to disk), short timeouts, no
  // cache or cookies, and the no-redirect delegate above.
  private static let session: URLSession = {
    let c = URLSessionConfiguration.ephemeral
    c.timeoutIntervalForRequest = 15
    c.timeoutIntervalForResource = 20
    c.requestCachePolicy = .reloadIgnoringLocalCacheData
    c.urlCache = nil
    c.httpCookieStorage = nil
    return URLSession(configuration: c, delegate: NoRedirect(), delegateQueue: nil)
  }()

  // Sends one request to the desktop DAN and returns (HTTP status, body text). A non-empty `body`
  // means POST with JSON; otherwise GET. The token, if present, is sent as a Bearer header.
  // Replies over 8 MiB are rejected. Non-HTTP failures all map to one friendly "cannot reach" message.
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
// Flow: run() starts a URLSession download task and suspends until didCompleteWithError resumes
// it. Delegate callbacks arrive on a private serial queue; `lock` protects the fields that
// cancel() (called from another thread) shares with them. Outcome priority when finishing:
// saved file > recorded `problem` > user cancel > system error > plain success.
final class ModelDownload: NSObject, URLSessionDownloadDelegate, @unchecked Sendable {
  private let dest: URL
  private let progress: (Int64, Int64) -> Void
  private let lock = NSLock()
  private var task: URLSessionDownloadTask?
  private var cancelled = false
  // A user-facing reason the download failed, set by the delegate checks below.
  private var problem: String?
  // True once the verified file has been moved into place.
  private var saved = false
  // Continuation of the pending run() call.
  private var finish: CheckedContinuation<Void, Error>?
  // Time of the last progress callback, used to throttle updates.
  private var shown = Date.distantPast

  init(dest: URL, progress: @escaping (Int64, Int64) -> Void) {
    self.dest = dest
    self.progress = progress
  }

  // Performs the download and returns when it has finished, failed or been cancelled.
  func run(_ link: String) async throws {
    guard let url = Net.modelLink(link) else { throw Failure("Use an https:// link to a .gguf file.") }
    // Long resource timeout (6 h) because models are large; the per-request timeout catches stalls.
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
      // cancel() may have run before the task existed; honor it now.
      if stop { t.cancel() }
    }
  }

  // Requests cancellation. Safe from any thread and safe to call before the task starts.
  func cancel() {
    lock.lock()
    cancelled = true
    let t = task
    lock.unlock()
    t?.cancel()
  }

  // Redirect policy: follow only redirects that stay on HTTPS (model hosts redirect to CDNs);
  // an HTTP redirect aborts the download so the file is never fetched unencrypted.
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

  // Progress callback. Enforces the size cap on the announced and the actual size, then reports
  // progress at most every 0.25 s to avoid flooding the web view.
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

  // Called with the finished temporary file. Accepts only HTTP 200 and a file starting with the
  // magic bytes "GGUF", then replaces the old model, and excludes the (large) file from iCloud/device backups.
  // Failures are recorded in `problem` and reported from didCompleteWithError.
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

  // Always the last callback: resumes run() exactly once (finish is cleared) using the outcome priority above.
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
