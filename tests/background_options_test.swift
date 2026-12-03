import Foundation

@main
struct BackgroundOptionsTests {
    static func gate(_ mode: BackgroundMode) -> BackgroundMaskGate {
        var gate = BackgroundMaskGate()
        gate.setMode(mode)
        return gate
    }

    static func main() {
        // The stored value survives, and junk falls back to Off.
        precondition(BackgroundMode.allCases.map(\.rawValue) == ["off", "blur", "remove"])
        precondition(BackgroundMode(rawValue: "junk") == nil)

        // Off never touches the frame and never takes a mask.
        var off = BackgroundMaskGate()
        precondition(off.decide(width: 3840, height: 2160, now: 1) == .passThrough)
        precondition(!off.acceptMask(epoch: off.epoch, frameTime: 1))

        // On: a short wait for the first mask, then concealed, never the room.
        var slow = gate(.remove)
        precondition(slow.decide(width: 3840, height: 2160, now: 1) == .wait)
        precondition(slow.decide(width: 3840, height: 2160, now: 1.25) == .wait)
        precondition(slow.decide(width: 3840, height: 2160, now: 1.49) == .wait)
        precondition(slow.decide(width: 3840, height: 2160, now: 1.52) == .conceal)

        // With the first mask it is composited.
        var on = gate(.blur)
        precondition(on.decide(width: 3840, height: 2160, now: 1) == .wait)
        precondition(on.acceptMask(epoch: on.epoch, frameTime: 1))
        precondition(on.decide(width: 3840, height: 2160, now: 1.016) == .composite)

        // Blur <-> Remove keeps the mask: no concealed frame in between.
        on.setMode(.remove)
        precondition(on.decide(width: 3840, height: 2160, now: 1.033) == .composite)

        // A mask that stopped updating is not trusted; a new one is.
        precondition(on.decide(width: 3840, height: 2160, now: 1.3) == .composite)
        precondition(on.decide(width: 3840, height: 2160, now: 1.6) == .conceal)
        precondition(on.acceptMask(epoch: on.epoch, frameTime: 1.6))
        precondition(on.decide(width: 3840, height: 2160, now: 1.6) == .composite)

        // A new picture size drops the mask and refuses the late one.
        let before = on.epoch
        precondition(on.decide(width: 2160, height: 3840, now: 1.62) == .wait)
        precondition(!on.acceptMask(epoch: before, frameTime: 1.61))
        precondition(on.decide(width: 2160, height: 3840, now: 1.63) == .wait)
        precondition(on.acceptMask(epoch: on.epoch, frameTime: 1.63))
        precondition(on.decide(width: 2160, height: 3840, now: 1.64) == .composite)

        // Off and on again starts concealed, and a mask from before is refused.
        let old = on.epoch
        on.setMode(.off)
        precondition(on.decide(width: 2160, height: 3840, now: 1.65) == .passThrough)
        on.setMode(.blur)
        precondition(!on.acceptMask(epoch: old, frameTime: 1.65))
        precondition(on.decide(width: 2160, height: 3840, now: 1.66) == .wait)

        // A pause (no PC) starts over: no concealed first frame, no late mask.
        var paused = gate(.blur)
        precondition(paused.decide(width: 3840, height: 2160, now: 1) == .wait)
        let beforePause = paused.epoch
        precondition(paused.acceptMask(epoch: beforePause, frameTime: 1))
        precondition(paused.decide(width: 3840, height: 2160, now: 60) == .wait)
        precondition(!paused.acceptMask(epoch: beforePause, frameTime: 1.1))
        precondition(paused.decide(width: 3840, height: 2160, now: 60.02) == .wait)
        precondition(paused.acceptMask(epoch: paused.epoch, frameTime: 60.02))
        precondition(paused.decide(width: 3840, height: 2160, now: 60.04) == .composite)

        // A short render failure only skips frames. A lasting one blanks the
        // picture, keeps the mode (never the room), and retries once a second.
        var failing = gate(.blur)
        for _ in 1..<BackgroundMaskGate.maxRenderFailures {
            precondition(!failing.mustBlank())
            precondition(failing.renderFinished(succeeded: false) == .none)
        }
        precondition(failing.renderFinished(succeeded: true) == .none)
        for _ in 1..<BackgroundMaskGate.maxRenderFailures {
            precondition(failing.renderFinished(succeeded: false) == .none)
        }
        precondition(failing.renderFinished(succeeded: false) == .broke)
        precondition(failing.isBroken && failing.mode == .blur)
        for _ in 0..<2 {
            for _ in 1..<BackgroundMaskGate.brokenRetryFrames { precondition(failing.mustBlank()) }
            precondition(!failing.mustBlank())
            precondition(failing.renderFinished(succeeded: false) == .none)
        }
        precondition(failing.renderFinished(succeeded: true) == .recovered)
        precondition(!failing.isBroken && !failing.mustBlank())

        // Person detection: one at a time, about 30 a second, fewer when hot.
        var pacer = MaskRequestPacer()
        precondition(pacer.decide(now: 1, thermal: .nominal) == .start)
        precondition(pacer.decide(now: 1.0167, thermal: .nominal) == .skip)
        precondition(pacer.finished(run: pacer.run))
        precondition(pacer.decide(now: 1.0167, thermal: .nominal) == .skip)
        precondition(pacer.decide(now: 1.0333, thermal: .nominal) == .start)
        precondition(pacer.finished(run: pacer.run))
        precondition(pacer.decide(now: 1.0667, thermal: .serious) == .skip)
        precondition(pacer.decide(now: 1.1, thermal: .serious) == .start)
        precondition(pacer.finished(run: pacer.run))
        precondition(pacer.decide(now: 1.1667, thermal: .critical) == .skip)
        precondition(pacer.decide(now: 1.2, thermal: .critical) == .start)
        precondition(pacer.finished(run: pacer.run))
        // Every interval leaves time for the mask to stay fresh.
        for thermal in [ProcessInfo.ThermalState.nominal, .fair, .serious, .critical] {
            precondition(MaskRequestPacer.minSecondsBetweenMasks(thermal: thermal) * 2 <
                         BackgroundMaskGate.maxMaskAgeSeconds)
        }

        // A hung request is given up, its late answer is refused, and after too
        // many of them it is reported once and not started again.
        var hung = MaskRequestPacer()
        precondition(hung.decide(now: 0, thermal: .nominal) == .start)
        let first = hung.run
        precondition(hung.decide(now: 1.9, thermal: .nominal) == .skip)
        precondition(hung.decide(now: 2.1, thermal: .nominal) == .restart)
        precondition(hung.decide(now: 4.2, thermal: .nominal) == .restart)
        precondition(hung.decide(now: 6.3, thermal: .nominal) == .stuck)
        precondition(hung.decide(now: 6.4, thermal: .nominal) == .skip)
        // One hung request ends after all: there is room for a new try.
        precondition(!hung.finished(run: first))
        precondition(hung.decide(now: 6.5, thermal: .nominal) == .restart)
        precondition(hung.finished(run: hung.run))
        precondition(hung.decide(now: 6.6, thermal: .nominal) == .start)

        print("background_options_test passed")
    }
}
