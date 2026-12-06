#include "gpu_frame_publisher.h"

#include <cstdio>
#include <dxgi.h>
#include <dxgi1_2.h>

#include "gpu_control_mapping.h"

extern "C" {
#include <libavutil/frame.h>
#include <libavutil/pixfmt.h>
}

using iphone_camera::gpu_transport::ControlBlock;
using iphone_camera::gpu_transport::FrameSlot;

static int64_t current_time_100ns() noexcept {
    FILETIME file_time{};
    GetSystemTimeAsFileTime(&file_time);
    ULARGE_INTEGER value{};
    value.LowPart = file_time.dwLowDateTime;
    value.HighPart = file_time.dwHighDateTime;
    return static_cast<int64_t>(value.QuadPart);
}

GpuFramePublisher::~GpuFramePublisher() { Reset(); }

void GpuFramePublisher::Reset() noexcept {
    for (auto& mutex : mutexes_) mutex.Reset();
    for (auto& texture : textures_) texture.Reset();
    for (auto& handle : shared_handles_) {
        if (handle) CloseHandle(handle);
        handle = nullptr;
    }
    context_.Reset();
    device_.Reset();
    if (control_) UnmapViewOfFile(control_);
    control_ = nullptr;
    if (mapping_) CloseHandle(mapping_);
    mapping_ = nullptr;
    sequence_ = 0;
}

void GpuFramePublisher::Invalidate() noexcept {
    if (control_) {
        control_->magic = 0;
        MemoryBarrier();
    }
    Reset();
}

GpuPublishResult GpuFramePublisher::Fail(const char* what, HRESULT hr) noexcept {
    fprintf(stderr, "ERROR: GPU ring %s failed: 0x%08lX; the OBS GPU source shows nothing; retrying in about %u s\n",
            what, static_cast<unsigned long>(hr), gpu_ring::PublishGate::kRetryFrames / 60);
    Invalidate();
    gate_.OnFailure();
    return GpuPublishResult::Failed;
}

HRESULT GpuFramePublisher::Initialize(const AVFrame* frame, uint64_t source_timestamp_us) {
    if (!frame || frame->format != AV_PIX_FMT_D3D11 || !frame->data[0]) return E_INVALIDARG;
    auto* decoder_texture = reinterpret_cast<ID3D11Texture2D*>(frame->data[0]);
    decoder_texture->GetDevice(device_.GetAddressOf());
    if (!device_) return E_FAIL;
    device_->GetImmediateContext(&context_);
    D3D11_TEXTURE2D_DESC source_desc{};
    decoder_texture->GetDesc(&source_desc);
    // HEVC decoder surfaces are coded-size aligned (for example 4096x2176
    // for a visible 3840x2160 frame). Advertise/copy the visible frame, not
    // that padded allocation, otherwise the OBS GPU source rejects the ring.
    if (!gpu_ring::IsRingSize(frame->width, frame->height) || source_desc.Format != DXGI_FORMAT_NV12) {
        fprintf(stderr, "ERROR: unsupported GPU frame: visible=%dx%d surface=%ux%u format=%u\n",
                frame->width, frame->height, source_desc.Width, source_desc.Height,
                static_cast<unsigned>(source_desc.Format));
        return E_INVALIDARG;
    }

    mapping_ = gpu_ring::OpenOrCreateControlMapping(iphone_camera::gpu_transport::kControlMappingName,
                                                    sizeof(ControlBlock));
    if (!mapping_) return HRESULT_FROM_WIN32(GetLastError());
    control_ = static_cast<ControlBlock*>(MapViewOfFile(mapping_, FILE_MAP_WRITE,
                                                         0, 0, sizeof(ControlBlock)));
    if (!control_) return HRESULT_FROM_WIN32(GetLastError());
    // A new mapping is zero-filled. An existing one (the OBS source keeps it
    // open) may have been invalidated by Invalidate(), which leaves the
    // generation in place, so read it whether or not the block is valid:
    // every re-created ring gets a new generation while the mapping lives.
    const uint32_t previous_generation = control_->generation;
    // Build the whole block first: the OBS source keeps showing its last frame
    // until the new ring is ready, instead of going black while it is created.
    ControlBlock next{};
    next.version = iphone_camera::gpu_transport::kVersion;
    next.size = sizeof(next);
    next.width = static_cast<uint32_t>(frame->width);
    next.height = static_cast<uint32_t>(frame->height);
    // The decoder does not know the phone's frame rate; the OBS GPU source
    // shows the newest frame whatever this says.
    next.frame_rate_numerator = 60;
    next.frame_rate_denominator = 1;
    next.producer_pid = GetCurrentProcessId();
    next.generation = previous_generation + 1;

    Microsoft::WRL::ComPtr<IDXGIDevice> dxgi_device;
    Microsoft::WRL::ComPtr<IDXGIAdapter> adapter;
    DXGI_ADAPTER_DESC adapter_desc{};
    if (FAILED(device_.As(&dxgi_device)) || FAILED(dxgi_device->GetAdapter(&adapter)) ||
        FAILED(adapter->GetDesc(&adapter_desc))) return E_FAIL;
    next.adapter.low_part = adapter_desc.AdapterLuid.LowPart;
    next.adapter.high_part = adapter_desc.AdapterLuid.HighPart;

    // Do not clone the decoder descriptor: it carries decoder-only flags and
    // a coded-size array layout that cannot be turned into a shared texture.
    D3D11_TEXTURE2D_DESC ring_desc{};
    ring_desc.Width = static_cast<UINT>(frame->width);
    ring_desc.Height = static_cast<UINT>(frame->height);
    ring_desc.MipLevels = 1;
    ring_desc.ArraySize = 1;
    ring_desc.Format = DXGI_FORMAT_NV12;
    ring_desc.SampleDesc.Count = 1;
    ring_desc.SampleDesc.Quality = 0;
    ring_desc.Usage = D3D11_USAGE_DEFAULT;
    ring_desc.BindFlags = D3D11_BIND_SHADER_RESOURCE;
    ring_desc.CPUAccessFlags = 0;
    // The documented D3D11.1 cross-process path. Legacy GetSharedHandle
    // resources leave validation driver-defined and fail on some AMD paths.
    ring_desc.MiscFlags = D3D11_RESOURCE_MISC_SHARED_NTHANDLE |
                         D3D11_RESOURCE_MISC_SHARED_KEYEDMUTEX;
    for (uint32_t i = 0; i < iphone_camera::gpu_transport::kSlotCount; ++i) {
        HRESULT create_hr = device_->CreateTexture2D(&ring_desc, nullptr, &textures_[i]);
        if (FAILED(create_hr)) {
            fprintf(stderr, "ERROR: GPU ring CreateTexture2D failed: 0x%08lX\n",
                    static_cast<unsigned long>(create_hr));
            return create_hr;
        }
        HRESULT mutex_hr = textures_[i].As(&mutexes_[i]);
        if (FAILED(mutex_hr)) {
            fprintf(stderr, "ERROR: GPU ring IDXGIKeyedMutex query failed: 0x%08lX\n",
                    static_cast<unsigned long>(mutex_hr));
            return mutex_hr;
        }
        Microsoft::WRL::ComPtr<IDXGIResource1> resource;
        HRESULT resource_hr = textures_[i].As(&resource);
        if (FAILED(resource_hr)) return resource_hr;
        HRESULT share_hr = resource->CreateSharedHandle(nullptr,
                                                         DXGI_SHARED_RESOURCE_READ | DXGI_SHARED_RESOURCE_WRITE,
                                                         nullptr, &shared_handles_[i]);
        if (FAILED(share_hr)) {
            fprintf(stderr, "ERROR: GPU ring CreateSharedHandle failed: 0x%08lX\n",
                    static_cast<unsigned long>(share_hr));
            return share_hr;
        }
        next.slots[i].shared_texture_handle =
            static_cast<uint64_t>(reinterpret_cast<uintptr_t>(shared_handles_[i]));
        next.slots[i].producer_key = 0;
        next.slots[i].consumer_key = 1;
        // Newly-created keyed mutexes start with key zero, owned by producer.
    }
    origin_source_us_ = source_timestamp_us;
    origin_time_100ns_ = current_time_100ns();
    // Invalidate first and publish magic last. A reader then observes either a
    // complete old block, a retryable invalid block, or a complete new block,
    // never a mixed producer generation.
    control_->magic = 0;
    MemoryBarrier();
    next.magic = 0;
    CopyMemory(control_, &next, sizeof(next));
    MemoryBarrier();
    control_->magic = iphone_camera::gpu_transport::kMagic;
    fprintf(stdout, "INFO: GPU ring ready for the OBS GPU source (generation %lu)\n",
            static_cast<unsigned long>(control_->generation));
    return S_OK;
}

GpuPublishResult GpuFramePublisher::Publish(const AVFrame* frame, uint64_t source_timestamp_us) {
    if (!frame || frame->format != AV_PIX_FMT_D3D11 || !frame->data[0]) return GpuPublishResult::Skipped;
    switch (gate_.OnFrame(frame->width, frame->height, control_ != nullptr)) {
    case gpu_ring::PublishGate::Step::TearDownAndSkip:
        Invalidate();
        [[fallthrough]];
    case gpu_ring::PublishGate::Step::Skip:
        if (gate_.ReportUnsupported()) {
            fprintf(stderr, "WARN: --gpu-ring takes 1280x720, 1920x1080 or 3840x2160 (either orientation) "
                            "but the phone sends %dx%d; the OBS GPU source shows nothing until it sends one\n",
                    frame->width, frame->height);
        }
        return GpuPublishResult::Skipped;
    case gpu_ring::PublishGate::Step::Recreate:
        // The phone changed preset or orientation: set the ring up again at the
        // new size. The OBS source keeps its last frame until the new ring is
        // ready, then follows the new generation.
        fprintf(stdout, "INFO: GPU ring follows the stream to %dx%d\n", frame->width, frame->height);
        Invalidate();
        break;
    case gpu_ring::PublishGate::Step::Publish:
        break;
    }
    if (!control_) {
        // A failure part way leaves control_ set with some textures missing:
        // take everything down so the next attempt starts clean.
        const HRESULT hr = Initialize(frame, source_timestamp_us);
        if (FAILED(hr)) return Fail("setup", hr);
    }
    auto* decoder_texture = reinterpret_cast<ID3D11Texture2D*>(frame->data[0]);
    const uint32_t slot_index = static_cast<uint32_t>(sequence_ % iphone_camera::gpu_transport::kSlotCount);
    const FrameSlot& published = control_->slots[slot_index];
    // A producer must never block the USB/decode loop when OBS is not pulling
    // samples. WAIT_TIMEOUT is a positive Win32 value, so FAILED(hr) is not a
    // valid test here; only S_OK grants ownership of the keyed mutex.
    HRESULT hr = mutexes_[slot_index]->AcquireSync(published.producer_key, 0);
    if (hr == WAIT_TIMEOUT) return GpuPublishResult::RingFull;
    if (hr != S_OK) return Fail("AcquireSync", FAILED(hr) ? hr : E_FAIL);
    D3D11_BOX visible_box{};
    visible_box.right = static_cast<UINT>(frame->width);
    visible_box.bottom = static_cast<UINT>(frame->height);
    visible_box.back = 1;
    context_->CopySubresourceRegion(textures_[slot_index].Get(), 0, 0, 0, 0,
                                    decoder_texture, static_cast<UINT>(reinterpret_cast<uintptr_t>(frame->data[1])),
                                    &visible_box);
    hr = mutexes_[slot_index]->ReleaseSync(published.consumer_key);
    if (hr != S_OK) return Fail("ReleaseSync", FAILED(hr) ? hr : E_FAIL);

    const uint64_t next_sequence = ++sequence_;
    FrameSlot& slot = control_->slots[slot_index];
    slot.timestamp_100ns = origin_time_100ns_ + static_cast<int64_t>(source_timestamp_us - origin_source_us_) * 10;
    slot.duration_100ns = 166667;
    MemoryBarrier();
    slot.sequence = next_sequence;
    InterlockedExchange64(reinterpret_cast<volatile LONG64*>(&control_->latest_sequence),
                          static_cast<LONG64>(next_sequence));
    return GpuPublishResult::Published;
}
