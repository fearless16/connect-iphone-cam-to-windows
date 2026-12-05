import CoreGraphics
import Foundation

// The user's stream choices: output orientation and quality preset.
// Both persist in UserDefaults; CameraStreamer applies them.

enum OutputOrientation: String {
    case landscape
    case portrait

    static let preferenceKey = "camera.outputOrientation"

    static var stored: OutputOrientation {
        guard let value = UserDefaults.standard.string(forKey: preferenceKey),
              let orientation = OutputOrientation(rawValue: value) else {
            return .landscape
        }
        return orientation
    }

    var title: String { rawValue.capitalized }
    var rotationAngle: CGFloat { self == .portrait ? 90 : 0 }
}

/// Output quality presets: the 60 fps ladder, plus Cinematic at 30 fps,
/// Apple's limit for it. The chosen preset sets the camera,
/// the capture format and the encoder bit rate; it never changes the wire format.
enum StreamPreset: String, CaseIterable {
    case p720 = "720p60"
    case p1080 = "1080p60"
    case p2160 = "4K60"
    case cinematic1080 = "Cinematic 1080p30"
    case cinematic2160 = "Cinematic 4K30"

    /// The 60 fps presets, lowest first. The quality advisor steps only along these.
    static let ladder: [StreamPreset] = [.p720, .p1080, .p2160]

    static let preferenceKey = "stream.preset"
    static var stored: StreamPreset {
        guard let value = UserDefaults.standard.string(forKey: preferenceKey),
              let preset = StreamPreset(rawValue: value) else { return .p2160 }
        return preset
    }

    /// Cinematic Video runs on the rear Dual Wide camera only.
    var isCinematic: Bool { self == .cinematic1080 || self == .cinematic2160 }
    var width: Int {
        switch self {
        case .p720: return 1280
        case .p1080, .cinematic1080: return 1920
        case .p2160, .cinematic2160: return 3840
        }
    }
    var height: Int {
        switch self {
        case .p720: return 720
        case .p1080, .cinematic1080: return 1080
        case .p2160, .cinematic2160: return 2160
        }
    }
    var frameRate: Int { isCinematic ? 30 : 60 }
    var title: String {
        switch self {
        case .p720: return "720p"
        case .p1080: return "1080p"
        case .p2160: return "4K"
        case .cinematic1080: return "Cine 1080"
        case .cinematic2160: return "Cine 4K"
        }
    }

    /// Average bit rates in bits per second. Peak = average / 4 bytes per 1 s.
    /// Cinematic uses the rate of the same size.
    var bitRates: (usb: Int, wifi: Int) {
        switch self {
        case .p720: return (usb: 10_000_000, wifi: 8_000_000)
        case .p1080: return (usb: 20_000_000, wifi: 15_000_000)
        case .p2160: return (usb: 40_000_000, wifi: 25_000_000)
        case .cinematic1080: return StreamPreset.p1080.bitRates
        case .cinematic2160: return StreamPreset.p2160.bitRates
        }
    }
}
