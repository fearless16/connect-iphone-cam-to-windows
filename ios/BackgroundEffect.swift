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
/// Vision runs on its own queue, latest frame only, so the capture queue never
/// waits for it. `process` is called on the capture queue only.
final class BackgroundEffect {

    /// Any queue. The effect turned itself off or cannot find the person.
    var onStatus: ((String) -> Void)?
    /// Any queue. The mode changed without the user (the compositor failed).
    var onModeChanged: ((BackgroundMode) -> Void)?

    // lock protects gate, mask, visionBusy and visionFailureReported.
    private let lock = OSAllocatedUnfairLock()
    private var gate = BackgroundMaskGate()
    private var mask: CVPixelBuffer?
    private var visionBusy = false
    private var visionFailureReported = false

    private let visionQueue = DispatchQueue(label: "background.vision", qos: .userInitiated)
    // visionQueue only. The request keeps state between frames, so it is reused.
    private lazy var request: VNGeneratePersonSegmentationRequest = {
        let request = VNGeneratePersonSegmentationRequest()
        request.qualityLevel = .balanced
        request.outputPixelFormat = kCVPixelFormatType_OneComponent8
        return request
    }()

    // Capture queue only. No colour management: the camera's own colours go
    // through untouched, and the buffer attachments describe them.
    private lazy var context = CIContext(options: [.workingColorSpace: NSNull(),
                                                   .cacheIntermediates: false])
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
        visionFailureReported = false
        lock.unlock()
    }

    var mode: BackgroundMode {
        lock.lock()
        defer { lock.unlock() }
        return gate.mode
    }

    /// Returns the frame to encode, or nil when this frame must be skipped.
    func process(_ frame: CVPixelBuffer, at time: Double) -> CVPixelBuffer? {
        lock.lock()
        let decision = gate.decide(width: CVPixelBufferGetWidth(frame),
                                   height: CVPixelBufferGetHeight(frame), now: time)
        let mode = gate.mode
        let epoch = gate.epoch
        let currentMask = decision == .composite ? mask : nil
        let startVision = decision != .passThrough && !visionBusy
        if startVision { visionBusy = true }
        lock.unlock()

        guard decision != .passThrough else { return frame }
        if startVision { requestMask(for: frame, at: time, epoch: epoch) }

        // No free buffer means the encoder is behind: skip this frame. That is not
        // a compositor failure, so it never turns the background off.
        guard let output = makeOutput(like: frame) else { return nil }
        let rendered = autoreleasepool { render(frame, mask: currentMask, mode: mode, into: output) }
        lock.lock()
        let giveUp = gate.renderFinished(succeeded: rendered)
        if giveUp {
            gate.setMode(.off)
            mask = nil
        }
        lock.unlock()
        if giveUp {
            onStatus?("Background failed • turned off to keep the stream live")
            onModeChanged?(.off)
        }
        return rendered ? output : nil
    }

    private func requestMask(for frame: CVPixelBuffer, at time: Double, epoch: UInt64) {
        visionQueue.async { [weak self] in
            guard let self else { return }
            var result: CVPixelBuffer?
            var failure = "no mask"
            autoreleasepool {
                do {
                    // The capture connection already rotated the picture.
                    try VNImageRequestHandler(cvPixelBuffer: frame, orientation: .up, options: [:])
                        .perform([self.request])
                    result = self.request.results?.first?.pixelBuffer
                } catch {
                    failure = error.localizedDescription
                }
            }
            self.lock.lock()
            self.visionBusy = false
            if let result, self.gate.acceptMask(epoch: epoch, frameTime: time) { self.mask = result }
            let firstFailure = result == nil && !self.visionFailureReported
            if firstFailure { self.visionFailureReported = true }
            self.lock.unlock()
            if firstFailure { self.onStatus?("Person detection failed: \(failure)") }
        }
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
