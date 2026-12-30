import Foundation

// Swift wrapper around the C engine API (engine/dan_engine.h, which the Xcode project uses
// directly as its bridging header so the C functions are visible here). The C engine must be driven from one thread at a time,
// so every call except stop goes through a single serial queue; stop is thread-safe and may be
// called from anywhere to interrupt a running chat.
/// The on-device chat engine, used from one serial queue.
final class Engine {
  private let queue = DispatchQueue(label: "dan.engine", qos: .userInitiated)

  // Runs `work` on the engine queue without blocking the caller's thread: the async call
  // suspends until the work returns. The C functions return "" on success or an error string,
  // which is thrown as a Failure so callers get normal Swift error handling.
  private func run(_ work: @escaping () -> String) async throws {
    let error: String = await withCheckedContinuation { done in
      queue.async { done.resume(returning: work()) }
    }
    if !error.isEmpty { throw Failure(error) }
  }

  // Loads the GGUF model at `path` (dan_load).
  func load(_ path: String) async throws {
    try await run { String(cString: dan_load(path)) }
  }

  // Frees the model (dan_unload). Errors cannot occur, and `try?` ignores the unused throw path.
  func unload() async {
    try? await run {
      dan_unload()
      return ""
    }
  }

  // Interrupts a running chat (dan_stop) / clears a leftover stop before the next chat (dan_reset_stop).
  // These call straight into C without the queue, because they must work while the queue is busy generating.
  func stop() { dan_stop() }
  func resetStop() { dan_reset_stop() }

  // Box that carries the Swift piece callback through the C `void *user` pointer.
  private final class Sink {
    let piece: (String) -> Void
    init(_ piece: @escaping (String) -> Void) { self.piece = piece }
  }

  // Runs one chat turn (dan_chat). `turns` alternate user/assistant and end with a user message.
  // Streamed text is delivered to `piece` on the engine queue. Memory handling: the C API wants
  // an array of C strings, so each turn is copied with strdup and freed afterwards (defer);
  // the Sink is passed unretained and kept alive by withExtendedLifetime for the whole call.
  func chat(_ turns: [String], piece: @escaping (String) -> Void) async throws {
    try await run {
      let sink = Sink(piece)
      let copies = turns.map { strdup($0) }
      defer { copies.forEach { free($0) } }
      var pointers = copies.map { UnsafePointer($0) }
      let user = Unmanaged.passUnretained(sink).toOpaque()
      return withExtendedLifetime(sink) {
        String(
          cString: dan_chat(
            &pointers, Int32(turns.count),
            { text, user in
              guard let text, let user else { return }
              Unmanaged<Sink>.fromOpaque(user).takeUnretainedValue().piece(String(cString: text))
            }, user))
      }
    }
  }
}
