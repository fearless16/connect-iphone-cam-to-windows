import CoreImage
import CoreImage.CIFilterBuiltins
import CoreVideo
import Foundation
import Vision
import os

/// Background blur / removal with Apple's own person segmentation (Vision) and
/// Core Image. It takes a camera frame and returns one of the same size and pixel
/// format: the capture format, frame rate and bit rate are not its business (T5.12).
///
/// Drawing and person detection each run on their own queue, so neither holds up
/// the camera. Frames come out in the order they went in.
final class BackgroundEffect {

    /// Any queue. The effect cannot draw or cannot find the person.
    var onStatus: ((String) -> Void)?

    // lock protects gate, mask, pacer, pendingFrames and visionFailureReportedAt.
    private let lock = OSAllocatedUnfairLock()
    private var gate = BackgroundMaskGate()
    private var mask: CVPixelBuffer?
    private var pacer = MaskRequestPacer()
    private var pendingFrames = 0
    private var visionFailureReportedAt: Double?
    private static let visionFailureRepeatSeconds = 30.0

    /// One frame being drawn and one waiting. More only adds delay and keeps
    /// camera buffers away from the camera.
    private static let maxPendingFrames = 2
    private let renderQueue = DispatchQueue(label: "background.render", qos: .userInteractive)

    /// One Vision request with its queue. The request keeps state between frames,
    /// so it is reused; a hung one is replaced together with its queue.
    private final class Detector {
        let queue = DispatchQueue(label: "background.vision", qos: .userInitiated)
        let request: VNGeneratePersonSegmentationRequest = {
            let request = VNGeneratePersonSegmentationRequest()
            request.qualityLevel = .balanced
            request.outputPixelFormat = kCVPixelFormatType_OneComponent8
            return request
        }()
    }

    // renderQueue only, all of the following. No colour management: the camera's
    // own colours go through untouched, and the buffer attachments describe them.
    private var detector = Detector()
    private lazy var context = CIContext(options: [.workingColorSpace: NSNull(),
                                                   .cacheIntermediates: false])
    private var blankBuffer: CVPixelBuffer?
    private var pool: CVPixelBufferPool?
    private var poolWidth = 0
    private var poolHeight = 0
    private var poolFormat: OSType = 0
    /// Bounds memory: the encoder holds at most a couple of frames.
    private static let maxPoolBuffers = 6

    func setMode(_ mode: BackgroundMode) {
        lock.lock()
        gate.setMode(mode)
        if mode == .off { mask = nil }
        visionFailureReportedAt = nil
        lock.unlock()
    }

    var mode: BackgroundMode {
        lock.lock()
        defer { lock.unlock() }
        return gate.mode
    }

    /// Capture queue. False: no background, and every earlier frame was delivered,
    /// so the caller may use the camera frame as it is.
    var isActive: Bool {
        lock.lock()
        defer { lock.unlock() }
        return gate.mode != .off || pendingFrames > 0
    }

    /// Capture queue only, never waits. `deliver` gets the frame to encode on the
    /// render queue, or nil when this frame must be skipped.
    func process(_ frame: CVPixelBuffer, at time: Double, deliver: @escaping (CVPixelBuffer?) -> Void) {
        lock.lock()
        let accepted = pendingFrames < Self.maxPendingFrames
        if accepted { pendingFrames += 1 }
        lock.unlock()
        guard accepted else {
            deliver(nil)
            return
        }
        renderQueue.async { [weak self] in
            guard let self else { return }
            autoreleasepool { deliver(self.draw(frame, at: time)) }
            self.lock.lock()
            self.pendingFrames -= 1
            self.lock.unlock()
        }
    }

    private func draw(_ frame: CVPixelBuffer, at time: Double) -> CVPixelBuffer? {
        let thermal = ProcessInfo.processInfo.thermalState
        lock.lock()
        let decision = gate.decide(width: CVPixelBufferGetWidth(frame),
                                   height: CVPixelBufferGetHeight(frame), now: time)
        let mode = gate.mode
        let epoch = gate.epoch
        let currentMask = decision == .composite ? mask : nil
        let detection = decision == .passThrough ? .skip : pacer.decide(now: time, thermal: thermal)
        let run = pacer.run
        let blank = (decision == .composite || decision == .conceal) && gate.mustBlank()
        lock.unlock()

        guard decision != .passThrough else { return frame }
        switch detection {
        case .skip:
            break
        case .start:
            requestMask(for: frame, at: time, epoch: epoch, run: run)
        case .restart:
            detector = Detector()
            onStatus?("Person detection hung • restarted")
            requestMask(for: frame, at: time, epoch: epoch, run: run)
        case .stuck:
            onStatus?("Person detection stopped • picture hidden • restart the app or turn the background off")
        }
        if decision == .wait { return nil }
        if blank { return blankFrame(like: frame) }

        // No free buffer means the encoder is behind: skip this frame. That is not
        // a compositor failure, so it never blanks the picture.
        guard let output = makeOutput(like: frame) else { return nil }
        let rendered = render(frame, mask: currentMask, mode: mode, into: output)
        lock.lock()
        let event = gate.renderFinished(succeeded: rendered)
        let broken = gate.isBroken
        lock.unlock()
        switch event {
        case .none: break
        case .broke: onStatus?("Background failed • picture hidden until it works again")
        case .recovered: onStatus?("Background works again")
        }
        if rendered {
            blankBuffer = nil
            return output
        }
        return broken ? blankFrame(like: frame) : nil
    }

    private func requestMask(for frame: CVPixelBuffer, at time: Double, epoch: UInt64, run: UInt64) {
        let detector = self.detector
        detector.queue.async { [weak self] in
            var result: CVPixelBuffer?
            var failure = "no mask"
            autoreleasepool {
                do {
                    // The capture connection already rotated the picture.
                    try VNImageRequestHandler(cvPixelBuffer: frame, orientation: .up, options: [:])
                        .perform([detector.request])
                    result = detector.request.results?.first?.pixelBuffer
                } catch {
                    failure = error.localizedDescription
                }
            }
            guard let self else { return }
            self.lock.lock()
            let current = self.pacer.finished(run: run)
            if current, let result, self.gate.acceptMask(epoch: epoch, frameTime: time) { self.mask = result }
            let sinceReport = self.visionFailureReportedAt.map { abs(time - $0) } ?? .infinity
            let reportFailure = current && result == nil && sinceReport >= Self.visionFailureRepeatSeconds
            if reportFailure { self.visionFailureReportedAt = time }
            self.lock.unlock()
            if reportFailure { self.onStatus?("Person detection failed: \(failure)") }
        }
    }

    /// A black picture that needs neither the GPU nor the room. It stands in while
    /// the compositor is broken, so the stream stays alive without showing anything.
    private func blankFrame(like frame: CVPixelBuffer) -> CVPixelBuffer? {
        if let blankBuffer, CVPixelBufferGetWidth(blankBuffer) == CVPixelBufferGetWidth(frame),
           CVPixelBufferGetHeight(blankBuffer) == CVPixelBufferGetHeight(frame) {
            return blankBuffer
        }
        blankBuffer = nil
        guard let buffer = makeOutput(like: frame), CVPixelBufferGetPlaneCount(buffer) == 2,
              CVPixelBufferLockBaseAddress(buffer, []) == kCVReturnSuccess else { return nil }
        defer { CVPixelBufferUnlockBaseAddress(buffer, []) }
        // Black in video-range YCbCr: luma 16, chroma 128.
        for (plane, value) in [(0, Int32(16)), (1, Int32(128))] {
            guard let base = CVPixelBufferGetBaseAddressOfPlane(buffer, plane) else { return nil }
            memset(base, value, CVPixelBufferGetBytesPerRowOfPlane(buffer, plane) *
                                CVPixelBufferGetHeightOfPlane(buffer, plane))
        }
        blankBuffer = buffer
        return buffer
    }

    /// A nil mask conceals the whole picture.
    private func render(_ frame: CVPixelBuffer, mask: CVPixelBuffer?, mode: BackgroundMode,
                        into output: CVPixelBuffer) -> Bool {
        let picture = CIImage(cvPixelBuffer: frame, options: [.colorSpace: NSNull()])
        let backdrop = mode == .blur ? blurred(picture)
                                     : CIImage(color: CIColor(red: 0, green: 1, blue: 0)).cropped(to: picture.extent)
        var composed = backdrop
        if let mask {
            let maskImage = CIImage(cvPixelBuffer: mask, options: [.colorSpace: NSNull()])
            let blend = CIFilter.blendWithMask()
            blend.inputImage = picture
            blend.backgroundImage = backdrop
            blend.maskImage = maskImage.transformed(by: CGAffineTransform(
                scaleX: picture.extent.width / maskImage.extent.width,
                y: picture.extent.height / maskImage.extent.height))
            guard let result = blend.outputImage else { return false }
            composed = result.cropped(to: picture.extent)
        }
        let destination = CIRenderDestination(pixelBuffer: output)
        destination.colorSpace = nil
        do {
            _ = try context.startTask(toRender: composed, to: destination).waitUntilCompleted()
        } catch {
            return false
        }
        return true
    }

    /// Blurs a 1/8 copy: the same look as a full-size blur at a fraction of the GPU work.
    private func blurred(_ picture: CIImage) -> CIImage {
        let scale: CGFloat = 1.0 / 8.0
        let blur = CIFilter.gaussianBlur()
        blur.inputImage = picture.transformed(by: CGAffineTransform(scaleX: scale, y: scale)).clampedToExtent()
        blur.radius = Float(max(picture.extent.width, picture.extent.height) * scale / 48)
        return (blur.outputImage ?? picture)
            .transformed(by: CGAffineTransform(scaleX: 1 / scale, y: 1 / scale))
            .cropped(to: picture.extent)
    }

    private func makeOutput(like frame: CVPixelBuffer) -> CVPixelBuffer? {
        let width = CVPixelBufferGetWidth(frame)
        let height = CVPixelBufferGetHeight(frame)
        let format = CVPixelBufferGetPixelFormatType(frame)
        if pool == nil || width != poolWidth || height != poolHeight || format != poolFormat {
            let attributes: [String: Any] = [
                kCVPixelBufferPixelFormatTypeKey as String: format,
                kCVPixelBufferWidthKey as String: width,
                kCVPixelBufferHeightKey as String: height,
                kCVPixelBufferMetalCompatibilityKey as String: true,
                kCVPixelBufferIOSurfacePropertiesKey as String: [String: Any](),
            ]
            var created: CVPixelBufferPool?
            CVPixelBufferPoolCreate(kCFAllocatorDefault, nil, attributes as CFDictionary, &created)
            pool = created
            poolWidth = width
            poolHeight = height
            poolFormat = format
        }
        guard let pool else { return nil }
        let limit = [kCVPixelBufferPoolAllocationThresholdKey as String: Self.maxPoolBuffers] as CFDictionary
        var output: CVPixelBuffer?
        guard CVPixelBufferPoolCreatePixelBufferWithAuxAttributes(kCFAllocatorDefault, pool, limit,
                                                                  &output) == kCVReturnSuccess,
              let output else { return nil }
        // Before rendering: Core Image reads the YCbCr matrix from here, and the
        // encoder gets the same colour description as a plain camera frame.
        CVBufferPropagateAttachments(frame, output)
        return output
    }
}
