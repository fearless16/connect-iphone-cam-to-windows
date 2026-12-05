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
    /// After a start, a pause or a new picture size the first mask is worth a
    /// short wait: a concealed flash is worse than a few missing frames.
    static let maxWaitForFirstMaskSeconds = 0.5
    /// About 1 s at 60 fps. A broken compositor must not stop a live stream: the
    /// picture goes blank, never back to the real room.
    static let maxRenderFailures = 60
    /// While broken, one frame in this many tries the compositor again.
    static let brokenRetryFrames = 60

    enum Decision: Equatable { case passThrough, composite, conceal, wait }
    enum RenderEvent: Equatable { case none, broke, recovered }

    private(set) var mode = BackgroundMode.off
    /// Changes whenever masks of earlier frames stop being usable.
    private(set) var epoch: UInt64 = 0
    private var width = 0
    private var height = 0
    private var maskTime: Double?
    private var lastFrameTime: Double?
    private var waitingSince: Double?
    private var renderFailures = 0
    private var blankFrames = 0

    mutating func setMode(_ newMode: BackgroundMode) {
        guard newMode != mode else { return }
        // Blur and Remove use the same mask, so switching between them keeps it.
        if newMode == .off || mode == .off { invalidateMask() }
        renderFailures = 0
        mode = newMode
    }

    /// Call for every frame. A new size (preset or orientation) or a pause (no
    /// PC connected) drops the mask.
    mutating func decide(width: Int, height: Int, now: Double) -> Decision {
        guard mode != .off else { return .passThrough }
        let paused = lastFrameTime.map { abs(now - $0) > Self.maxMaskAgeSeconds } ?? true
        lastFrameTime = now
        if paused || width != self.width || height != self.height {
            self.width = width
            self.height = height
            invalidateMask()
        }
        if let maskTime {
            return abs(now - maskTime) <= Self.maxMaskAgeSeconds ? .composite : .conceal
        }
        let start = waitingSince ?? now
        waitingSince = start
        return abs(now - start) <= Self.maxWaitForFirstMaskSeconds ? .wait : .conceal
    }

    /// Returns false for a mask that belongs to an earlier mode or picture size.
    mutating func acceptMask(epoch: UInt64, frameTime: Double) -> Bool {
        guard epoch == self.epoch, mode != .off else { return false }
        maskTime = frameTime
        return true
    }

    /// The compositor failed for so long that the picture is blank for now.
    var isBroken: Bool { renderFailures >= Self.maxRenderFailures }

    /// Call for every frame that is about to be rendered. True: send a blank
    /// frame instead.
    mutating func mustBlank() -> Bool {
        guard isBroken else { return false }
        blankFrames += 1
        guard blankFrames >= Self.brokenRetryFrames else { return true }
        blankFrames = 0
        return false
    }

    mutating func renderFinished(succeeded: Bool) -> RenderEvent {
        let wasBroken = isBroken
        renderFailures = succeeded ? 0 : min(renderFailures + 1, Self.maxRenderFailures)
        if wasBroken == isBroken { return .none }
        blankFrames = 0
        return isBroken ? .broke : .recovered
    }

    private mutating func invalidateMask() {
        epoch &+= 1
        maskTime = nil
        waitingSince = nil
    }
}

/// Paces person detection: one request at a time, fewer when the phone is hot,
/// and a hung request is given up instead of concealing the picture forever.
struct MaskRequestPacer {
    /// Vision answers in milliseconds. Longer than this is hung.
    static let hangSeconds = 2.0
    /// A hung request keeps its thread and its camera frame, so this is bounded.
    static let maxAbandoned = 2
    /// Frames do not arrive exactly on the interval.
    static let toleranceSeconds = 0.004

    enum Decision: Equatable {
        case skip, start
        /// The running request hung: start again on a new queue.
        case restart
        /// Too many hung requests. Reported once.
        case stuck
    }

    /// Identifies the newest request: an answer of an older one is stale.
    private(set) var run: UInt64 = 0
    private var inFlightSince: Double?
    private var lastStart: Double?
    private var abandoned = 0
    private var stuckReported = false

    /// Less work when the phone is hot. The camera quality is not its business.
    static func minSecondsBetweenMasks(thermal: ProcessInfo.ThermalState) -> Double {
        switch thermal {
        case .nominal, .fair: return 1.0 / 30.0
        case .serious: return 1.0 / 15.0
        case .critical: return 1.0 / 10.0
        @unknown default: return 1.0 / 10.0
        }
    }

    mutating func decide(now: Double, thermal: ProcessInfo.ThermalState) -> Decision {
        if let since = inFlightSince {
            guard abs(now - since) > Self.hangSeconds else { return .skip }
            guard abandoned < Self.maxAbandoned else {
                defer { stuckReported = true }
                return stuckReported ? .skip : .stuck
            }
            abandoned += 1
            begin(now)
            return .restart
        }
        let interval = Self.minSecondsBetweenMasks(thermal: thermal) - Self.toleranceSeconds
        if let last = lastStart, abs(now - last) < interval { return .skip }
        begin(now)
        return .start
    }

    /// Returns false for a request that was given up: its answer must not be used.
    mutating func finished(run finishedRun: UInt64) -> Bool {
        guard finishedRun == run else {
            abandoned = max(0, abandoned - 1)
            return false
        }
        inFlightSince = nil
        stuckReported = false
        return true
    }

    private mutating func begin(_ now: Double) {
        run &+= 1
        inFlightSince = now
        lastStart = now
    }
}
