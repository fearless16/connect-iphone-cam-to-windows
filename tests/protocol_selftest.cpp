#include <cassert>
#include <cstdint>
#include <cstring>
#include <initializer_list>

#include "stream_protocol.h"

// Shared golden vector: tests/stream_header_test.swift asserts the same bytes
// for the Swift mirror, so both encoders are pinned to one wire layout.
static const uint8_t kGoldenHeader[STREAM_HEADER_SIZE] = {
    0x4D, 0x43, 0x50, 0x49, 0x2A, 0x00, 0x00, 0x00, 0xB1, 0x68, 0xDE,
    0x3A, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x04, 0x00, 0x00,
};

// Keepalive: frame 7, 1000 us, codec 0x7F, a 1-byte body (the reason).
static const uint8_t kGoldenKeepalive[STREAM_HEADER_SIZE] = {
    0x4D, 0x43, 0x50, 0x49, 0x07, 0x00, 0x00, 0x00, 0xE8, 0x03, 0x00,
    0x00, 0x00, 0x00, 0x00, 0x00, 0x7F, 0x01, 0x00, 0x00, 0x00,
};

int main() {
    uint8_t wire[STREAM_HEADER_SIZE] = {};
    stream_header_write(wire, 42, 987654321ULL, STREAM_CODEC_HEVC, 1024);
    assert(std::memcmp(wire, kGoldenHeader, STREAM_HEADER_SIZE) == 0);

    stream_header_t header = {};
    assert(stream_header_read(wire, &header));
    assert(header.magic == STREAM_MAGIC);
    assert(header.frame_number == 42);
    assert(header.timestamp_us == 987654321ULL);
    assert(header.codec == STREAM_CODEC_HEVC);
    assert(header.frame_size == 1024);
    assert(stream_header_is_valid(&header));

    wire[0] ^= 0xff;
    assert(!stream_header_read(wire, &header));

    stream_header_write(wire, 1, 1, 99, 1024);
    assert(stream_header_read(wire, &header));
    assert(!stream_header_is_valid(&header));

    stream_header_write(wire, 1, 1, STREAM_CODEC_HEVC, STREAM_MAX_FRAME_SIZE + 1);
    assert(stream_header_read(wire, &header));
    assert(!stream_header_is_valid(&header));

    // Keepalive packets carry exactly one reason byte and nothing else.
    static_assert(STREAM_CODEC_KEEPALIVE == 0x7F, "keepalive codec id");
    static_assert(STREAM_KEEPALIVE_SIZE == 1, "keepalive body size");
    static_assert(STREAM_KEEPALIVE_IDLE == 0, "keepalive reason idle");
    static_assert(STREAM_KEEPALIVE_RECONFIGURING == 1, "keepalive reason reconfiguring");
    stream_header_write(wire, 7, 1000ULL, STREAM_CODEC_KEEPALIVE, STREAM_KEEPALIVE_SIZE);
    assert(std::memcmp(wire, kGoldenKeepalive, STREAM_HEADER_SIZE) == 0);
    assert(stream_header_read(wire, &header));
    assert(stream_header_is_valid(&header));
    assert(stream_header_is_keepalive(&header));
    for (uint32_t size : {0u, 2u, 1024u}) {
        stream_header_write(wire, 7, 1000ULL, STREAM_CODEC_KEEPALIVE, size);
        assert(stream_header_read(wire, &header));
        assert(!stream_header_is_valid(&header));
    }
    stream_header_write(wire, 1, 1, STREAM_CODEC_HEVC, 1);
    assert(stream_header_read(wire, &header));
    assert(stream_header_is_valid(&header));
    assert(!stream_header_is_keepalive(&header));
    return 0;
}
