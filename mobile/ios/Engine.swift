import Foundation

/// The on-device chat engine, used from one serial queue.
final class Engine {
  private let queue = DispatchQueue(label: "dan.engine", qos: .userInitiated)

  private func run(_ work: @escaping () -> String) async throws {
    let error: String = await withCheckedContinuation { done in
      queue.async { done.resume(returning: work()) }
    }
    if !error.isEmpty { throw Failure(error) }
  }

  func load(_ path: String) async throws {
    try await run { String(cString: dan_load(path)) }
  }

  func unload() async {
    try? await run {
      dan_unload()
      return ""
    }
  }

  func stop() { dan_stop() }
  func resetStop() { dan_reset_stop() }

  private final class Sink {
    let piece: (String) -> Void
    init(_ piece: @escaping (String) -> Void) { self.piece = piece }
  }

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
