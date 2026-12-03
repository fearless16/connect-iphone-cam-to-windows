// Reproduces a reconnect while OBS is attached: the first phone session ends,
// the OBS source still holds the mapping open read-only, and the next session
// must get the same mapping back with write access.
#include <cassert>
#include <cstdint>

#include "gpu_control_mapping.h"

int main() {
    const wchar_t* name = L"Local\\IPhoneCameraStream.Test.ControlMapping";
    constexpr DWORD kSize = 4096;

    // Session 1 (receiver).
    HANDLE first = gpu_ring::OpenOrCreateControlMapping(name, kSize);
    assert(first);
    auto* view = static_cast<volatile uint32_t*>(MapViewOfFile(first, FILE_MAP_WRITE, 0, 0, kSize));
    assert(view);
    assert(view[0] == 0);  // a new mapping is zero-filled
    view[0] = 7;           // generation

    // The OBS source attaches and keeps its handle and view.
    HANDLE obs = OpenFileMappingW(FILE_MAP_READ, FALSE, name);
    assert(obs);
    const auto* obs_view = static_cast<const volatile uint32_t*>(MapViewOfFile(obs, FILE_MAP_READ, 0, 0, kSize));
    assert(obs_view && obs_view[0] == 7);

    // Session 1 ends: the receiver releases everything it holds.
    UnmapViewOfFile(const_cast<uint32_t*>(view));
    CloseHandle(first);

    // Session 2, same or another receiver process, OBS still attached.
    HANDLE second = gpu_ring::OpenOrCreateControlMapping(name, kSize);
    assert(second);
    auto* view2 = static_cast<volatile uint32_t*>(MapViewOfFile(second, FILE_MAP_WRITE, 0, 0, kSize));
    assert(view2);
    assert(view2[0] == 7);      // the same block: the previous generation survives
    view2[0] = 8;
    assert(obs_view[0] == 8);   // and OBS sees the new session's writes

    UnmapViewOfFile(const_cast<uint32_t*>(view2));
    CloseHandle(second);
    UnmapViewOfFile(const_cast<uint32_t*>(obs_view));
    CloseHandle(obs);

    // Everything closed: the next session starts from a fresh, zeroed mapping.
    HANDLE third = gpu_ring::OpenOrCreateControlMapping(name, kSize);
    assert(third);
    auto* view3 = static_cast<volatile uint32_t*>(MapViewOfFile(third, FILE_MAP_WRITE, 0, 0, kSize));
    assert(view3 && view3[0] == 0);
    UnmapViewOfFile(const_cast<uint32_t*>(view3));
    CloseHandle(third);
    return 0;
}
