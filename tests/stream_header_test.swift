import Foundation

// Shared golden vector with tests/protocol_selftest.cpp: the Swift mirror must
// encode byte-for-byte what protocol/stream_protocol.h writes.
@main
struct StreamHeaderTests {
    static let goldenHeader: [UInt8] = [
        0x4D, 0x43, 0x50, 0x49, 0x2A, 0x00, 0x00, 0x00, 0xB1, 0x68, 0xDE,
        0x3A, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x04, 0x00, 0x00,
    ]
    // Same bytes as kGoldenKeepalive in tests/protocol_selftest.cpp.
    static let goldenKeepalive: [UInt8] = [
        0x4D, 0x43, 0x50, 0x49, 0x07, 0x00, 0x00, 0x00, 0xE8, 0x03, 0x00,
        0x00, 0x00, 0x00, 0x00, 0x00, 0x7F, 0x01, 0x00, 0x00, 0x00,
    ]

    static func main() {
        let encoded = StreamHeader(
            magic: StreamHeader.magic,
            frameNumber: 42,
            timestampUs: 987_654_321,
            codec: StreamCodec.hevc.rawValue,
            frameSize: 1024
        ).encode()

        guard encoded.count == StreamHeader.size else {
            fatalError("StreamHeader.encode() wrote \(encoded.count) bytes; expected \(StreamHeader.size)")
        }
        guard Array(encoded) == goldenHeader else {
            fatalError("StreamHeader.encode() drifted from the C wire layout: \(Array(encoded))")
        }
        guard StreamHeader.maxFrameSize == 16_777_216 else {
            fatalError("StreamHeader.maxFrameSize drifted: \(StreamHeader.maxFrameSize)")
        }

        let keepalive = StreamHeader(
            magic: StreamHeader.magic,
            frameNumber: 7,
            timestampUs: 1000,
            codec: StreamCodec.keepalive.rawValue,
            frameSize: UInt32(StreamHeader.keepaliveSize)
        ).encode()
        guard Array(keepalive) == goldenKeepalive else {
            fatalError("keepalive header drifted from the C wire layout: \(Array(keepalive))")
        }
        guard StreamCodec.keepalive.rawValue == 0x7F, StreamHeader.keepaliveSize == 1,
              StreamKeepaliveReason.idle.rawValue == 0,
              StreamKeepaliveReason.reconfiguring.rawValue == 1 else {
            fatalError("keepalive constants drifted from stream_protocol.h")
        }
        print("stream_header_test: OK")
    }
}
