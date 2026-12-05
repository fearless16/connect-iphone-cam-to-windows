import Foundation

@main
struct CaptureStallPolicyTests {
    static func main() {
        // Live camera: nothing to do, whatever the session says.
        var live = CaptureStallPolicy()
        precondition(live.action(captureAge: 0.02, interrupted: false, now: 10) == .none)
        precondition(live.action(captureAge: 2.9, interrupted: true, now: 10) == .none)

        // A silent session that claims to run is restarted, but a slow start is not.
        var stalled = CaptureStallPolicy()
        precondition(stalled.action(captureAge: 3.5, interrupted: false, now: 103.5) == .none)
        precondition(stalled.action(captureAge: 4.5, interrupted: false, now: 104.5) == .restart)
        // Still silent: try again after 6, 12, 24, then every 30 s. It never gives up.
        var restarts: [TimeInterval] = []
        for tick in 1...200 {
            let now = 104.5 + Double(tick)
            if stalled.action(captureAge: 4.5 + Double(tick), interrupted: false, now: now) == .restart {
                restarts.append(Double(tick))
            }
        }
        precondition(restarts == [6, 18, 42, 72, 102, 132, 162, 192])

        // Frames came back: the next stall is handled at once again.
        precondition(stalled.action(captureAge: 0.1, interrupted: false, now: 400) == .none)
        precondition(stalled.action(captureAge: 4, interrupted: false, now: 404) == .restart)

        // Another recovery path has just started it: give the first frame time.
        var recovered = CaptureStallPolicy()
        recovered.sessionStarted(now: 50)
        precondition(recovered.action(captureAge: 40, interrupted: false, now: 51) == .none)
        precondition(recovered.action(captureAge: 45, interrupted: false, now: 56) == .restart)

        // iOS holds the camera: wait. It normally resumes by itself; restart only
        // when no frame came a few seconds after iOS let go.
        var held = CaptureStallPolicy()
        for tick in 3...120 {
            precondition(held.action(captureAge: Double(tick), interrupted: true, now: Double(tick)) == .waitForSystem)
        }
        precondition(held.action(captureAge: 121, interrupted: false, now: 121) == .none)
        precondition(held.action(captureAge: 125, interrupted: false, now: 125) == .none)
        precondition(held.action(captureAge: 126, interrupted: false, now: 126) == .restart)

        print("capture_stall_policy_test passed")
    }
}
