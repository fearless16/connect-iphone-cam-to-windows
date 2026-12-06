#include <cstdint>
#include <initializer_list>

#include "../windows/gpu_frame_transport.h"
#include "../windows/gpu_ring_publish_gate.h"

namespace {

using namespace iphone_camera::gpu_transport;

ControlBlock Block(uint32_t width, uint32_t height, uint32_t fps) {
    ControlBlock block{};
    block.magic = kMagic;
    block.version = kVersion;
    block.size = sizeof(block);
    block.width = width;
    block.height = height;
    block.frame_rate_numerator = fps;
    block.frame_rate_denominator = 1;
    return block;
}

}  // namespace

int main() {
    // The ring follows the stream size: every preset size, both orientations,
    // at 30 or 60 fps.
    const uint32_t sizes[][2] = {{3840, 2160}, {1920, 1080}, {1280, 720}};
    for (const auto& s : sizes) {
        for (uint32_t fps : {30u, 60u}) {
            if (!valid(Block(s[0], s[1], fps))) return 1;
            if (!valid(Block(s[1], s[0], fps))) return 2;
        }
    }
    if (valid(Block(3840, 2176, 60))) return 3;
    if (valid(Block(640, 480, 60))) return 4;
    if (valid(Block(1920, 1080, 25))) return 5;
    ControlBlock old = Block(3840, 2160, 60);
    old.version = 1;
    if (valid(old)) return 6;  // a v1 reader must never see a v2 block as its own

    // The producer gate and the shared layout agree on every size.
    for (uint32_t w = 0; w <= 4000; w += 8) {
        for (uint32_t h = 0; h <= 4000; h += 8) {
            if (gpu_ring::IsRingSize(static_cast<int>(w), static_cast<int>(h)) != valid(Block(w, h, 60))) return 7;
        }
    }
    return 0;
}
