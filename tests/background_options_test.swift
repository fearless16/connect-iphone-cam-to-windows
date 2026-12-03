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

        // On: concealed until the first mask, then composited.
        var on = gate(.blur)
        precondition(on.decide(width: 3840, height: 2160, now: 1) == .conceal)
        precondition(on.acceptMask(epoch: on.epoch, frameTime: 1))
        precondition(on.decide(width: 3840, height: 2160, now: 1.016) == .composite)

        // Blur <-> Remove keeps the mask: no concealed frame in between.
        on.setMode(.remove)
        precondition(on.decide(width: 3840, height: 2160, now: 1.033) == .composite)

        // A mask that stopped updating is not trusted; a new one is.
        precondition(on.decide(width: 3840, height: 2160, now: 1.6) == .conceal)
        precondition(on.acceptMask(epoch: on.epoch, frameTime: 1.6))
        precondition(on.decide(width: 3840, height: 2160, now: 1.6) == .composite)

        // A new picture size drops the mask and refuses the late one.
        let before = on.epoch
        precondition(on.decide(width: 2160, height: 3840, now: 1.62) == .conceal)
        precondition(!on.acceptMask(epoch: before, frameTime: 1.61))
        precondition(on.decide(width: 2160, height: 3840, now: 1.63) == .conceal)
        precondition(on.acceptMask(epoch: on.epoch, frameTime: 1.63))
        precondition(on.decide(width: 2160, height: 3840, now: 1.64) == .composite)

        // Off and on again starts concealed, and a mask from before is refused.
        let old = on.epoch
        on.setMode(.off)
        precondition(on.decide(width: 2160, height: 3840, now: 1.65) == .passThrough)
        on.setMode(.blur)
        precondition(!on.acceptMask(epoch: old, frameTime: 1.65))
        precondition(on.decide(width: 2160, height: 3840, now: 1.66) == .conceal)

        // A short render failure only skips frames; a lasting one gives up.
        var failing = gate(.blur)
        for _ in 1..<BackgroundMaskGate.maxRenderFailures {
            precondition(!failing.renderFinished(succeeded: false))
        }
        precondition(!failing.renderFinished(succeeded: true))
        for _ in 1..<BackgroundMaskGate.maxRenderFailures {
            precondition(!failing.renderFinished(succeeded: false))
        }
        precondition(failing.renderFinished(succeeded: false))

        print("background_options_test passed")
    }
}
