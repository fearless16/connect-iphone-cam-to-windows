import Foundation

// Pure rules for the background effect (T5.12). No I/O and no SDK types beyond
// Foundation, so it compiles and is tested on its own. The effect never reads or
// changes the preset, frame rate or bit rate.

/// What happens to everything behind the person.
enum BackgroundMode: String, CaseIterable {
    case off
    case blur
    /// Solid green behind the person: OBS removes it with its Chroma Key filter.
    case remove

    static let preferenceKey = "stream.background"
    static var stored: BackgroundMode {
        UserDefaults.standard.string(forKey: preferenceKey).flatMap(BackgroundMode.init(rawValue:)) ?? .off
    }

    var title: String {
        switch self {
        case .off: return "BG Off"
        case .blur: return "Blur"
        case .remove: return "Remove"
        }
    }
}

/// Decides, frame by frame, whether the newest person mask may be used. Without
/// a fresh mask of the same picture the whole frame is concealed, so the room
/// is never shown by accident.
struct BackgroundMaskGate {
    /// Vision answers within a frame or two; an older mask no longer fits.
    static let maxMaskAgeSeconds = 0.5
    /// About 1 s at 60 fps. A broken compositor must not stop a live stream.
    static let maxRenderFailures = 60

    enum Decision: Equatable { case passThrough, composite, conceal }

    private(set) var mode = BackgroundMode.off
    /// Changes whenever masks of earlier frames stop being usable.
    private(set) var epoch: UInt64 = 0
    private var width = 0
    private var height = 0
    private var maskTime: Double?
    private var renderFailures = 0

    mutating func setMode(_ newMode: BackgroundMode) {
        guard newMode != mode else { return }
        // Blur and Remove use the same mask, so switching between them keeps it.
        if newMode == .off || mode == .off { invalidateMask() }
        renderFailures = 0
        mode = newMode
    }

    /// Call for every frame. A new size (preset or orientation) drops the mask.
    mutating func decide(width: Int, height: Int, now: Double) -> Decision {
        guard mode != .off else { return .passThrough }
        if width != self.width || height != self.height {
            self.width = width
            self.height = height
            invalidateMask()
        }
        guard let maskTime, abs(now - maskTime) <= Self.maxMaskAgeSeconds else { return .conceal }
        return .composite
    }

    /// Returns false for a mask that belongs to an earlier mode or picture size.
    mutating func acceptMask(epoch: UInt64, frameTime: Double) -> Bool {
        guard epoch == self.epoch, mode != .off else { return false }
        maskTime = frameTime
        return true
    }

    /// Returns true when the effect has failed for so long that it must turn
    /// itself off to keep the stream alive.
    mutating func renderFinished(succeeded: Bool) -> Bool {
        guard !succeeded else {
            renderFailures = 0
            return false
        }
        renderFailures += 1
        return renderFailures >= Self.maxRenderFailures
    }

    private mutating func invalidateMask() {
        epoch &+= 1
        maskTime = nil
    }
}
