import Foundation

// Pure rule for a camera that stopped delivering frames. No I/O and no SDK types
// beyond Foundation, so it compiles and is tested on its own.

/// Decides, once per watchdog tick, whether a capture session without frames is
/// restarted. A session can look healthy (running, not interrupted) and still
/// deliver nothing, for example after the phone got hot.
struct CaptureStallPolicy {
    /// Also used to tell a live session from a silent one when the app resumes.
    static let stallSeconds = 3.0
    /// Longer than `stallSeconds`: a slow start or a preset change is not a stall.
    static let restartAfterSeconds = 4.0
    static let firstRetrySeconds = 6.0
    static let maxRetrySeconds = 30.0

    enum Action: Equatable {
        case none
        /// iOS holds the camera (heat, a call, another app). Only iOS can end that.
        case waitForSystem
        case restart
    }

    /// The last time the session was (re)started or iOS still held it: its first
    /// frame needs a moment, so it is not restarted again at once.
    private var lastRestart: TimeInterval?
    private var retrySeconds = CaptureStallPolicy.firstRetrySeconds

    /// `captureAge` is the time since the last camera frame, `now` a monotonic clock.
    mutating func action(captureAge: TimeInterval, interrupted: Bool, now: TimeInterval) -> Action {
        guard captureAge >= Self.stallSeconds else {
            lastRestart = nil
            retrySeconds = Self.firstRetrySeconds
            return .none
        }
        if interrupted {
            sessionStarted(now: now)
            retrySeconds = Self.firstRetrySeconds
            return .waitForSystem
        }
        guard captureAge >= Self.restartAfterSeconds else { return .none }
        if let last = lastRestart {
            guard now - last >= retrySeconds else { return .none }
            retrySeconds = min(retrySeconds * 2, Self.maxRetrySeconds)
        }
        lastRestart = now
        return .restart
    }

    /// Another recovery path started the session.
    mutating func sessionStarted(now: TimeInterval) {
        lastRestart = now
    }
}
