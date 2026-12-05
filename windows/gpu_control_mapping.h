#pragma once

// The named shared memory that carries the GPU ring's control block from
// receiver.exe --gpu-ring to the OBS GPU source. Windows SDK only; tested by
// tests/gpu_control_mapping_test.cpp.
//
// The OBS source keeps the mapping open between phone sessions, so the second
// session of one receiver process finds it already there. CreateFileMappingW
// asks for every standard right on an existing section, and the DACL below
// grants read and write only, so it fails with ERROR_ACCESS_DENIED: the ring
// never came back after a reconnect and OBS kept showing a frozen frame until
// the receiver was restarted. So an existing mapping is opened with exactly the
// rights the DACL grants, and created only when there is none.
#include <windows.h>
#include <sddl.h>

namespace gpu_ring {

// Returns null on failure with GetLastError() set.
inline HANDLE OpenOrCreateControlMapping(const wchar_t* name, DWORD size) noexcept {
    const HANDLE existing = OpenFileMappingW(FILE_MAP_READ | FILE_MAP_WRITE, FALSE, name);
    if (existing) return existing;

    PSECURITY_DESCRIPTOR security_descriptor = nullptr;
    if (!ConvertStringSecurityDescriptorToSecurityDescriptorW(
            L"D:(A;;GRGW;;;SY)(A;;GRGW;;;LS)(A;;GRGW;;;OW)",
            SDDL_REVISION_1, &security_descriptor, nullptr)) {
        return nullptr;
    }
    SECURITY_ATTRIBUTES attributes{};
    attributes.nLength = sizeof(attributes);
    attributes.lpSecurityDescriptor = security_descriptor;
    const HANDLE created = CreateFileMappingW(INVALID_HANDLE_VALUE, &attributes, PAGE_READWRITE,
                                              0, size, name);
    const DWORD error = GetLastError();
    LocalFree(security_descriptor);
    if (!created) SetLastError(error);
    return created;
}

}  // namespace gpu_ring
