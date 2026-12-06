// OBS source "iPhone 4K60 (GPU)": shows the frames receiver.exe --gpu-ring
// decodes, straight from the GPU. No Media Source, no MPEG-TS, no second
// decoder, no CPU copy of the picture.
//
//   receiver.exe --gpu-ring   D3D11VA decode -> 4 shared NV12 textures
//                             (keyed mutex) + control block
//                             Local\IPhoneCameraStream.GpuFrames.v2
//   this plugin (in OBS)      each OBS frame: take the newest ready texture,
//                             CopyResource into an OBS NV12 texture, draw it
//                             with a BT.709 limited-range NV12 -> RGB shader
//
// The Media Source path buffers on purpose (PTS pacing anchored at the first
// frame, FFmpeg frame threads). This source has no queue: whatever frame is
// newest when OBS renders is the one shown.
//
// Rules this file keeps: no per-frame logging or allocation; a missing or
// dying receiver never crashes OBS, the source just shows nothing; everything
// from the control block is validated before use.

#include <windows.h>
#include <d3d11_1.h>
#include <dxgi.h>
#include <wrl/client.h>

#include <cstdint>
#include <new>

#include <obs-module.h>
#include <graphics/graphics.h>
#include <media-io/video-io.h>

#include "../gpu_ring_reader.h"
#include "../gpu_frame_transport.h"

OBS_DECLARE_MODULE()

MODULE_EXPORT const char* obs_module_name(void) { return "iPhone 4K60 GPU Source"; }

MODULE_EXPORT const char* obs_module_description(void) {
    return "Shows receiver.exe --gpu-ring frames from GPU memory, without the Media Source.";
}

namespace {

namespace transport = iphone_camera::gpu_transport;
using Microsoft::WRL::ComPtr;

// The size OBS sees before the first ring is attached. After that the source
// is the size of the ring, which follows the phone's preset and orientation.
constexpr uint32_t kDefaultWidth = 3840;
constexpr uint32_t kDefaultHeight = 2160;
// Re-try opening the ring at most this often while no receiver is running.
constexpr uint32_t kAttachRetryTicks = 30;

constexpr char kEffect[] = R"(
uniform float4x4 ViewProj;
uniform texture2d image;
uniform texture2d image1;
uniform float4 color_vec0;
uniform float4 color_vec1;
uniform float4 color_vec2;
uniform float3 color_range_min;
uniform float3 color_range_max;

sampler_state def_sampler {
	Filter   = Linear;
	AddressU = Clamp;
	AddressV = Clamp;
};

struct VertInOut {
	float4 pos : POSITION;
	float2 uv  : TEXCOORD0;
};

VertInOut VSDefault(VertInOut vert_in)
{
	VertInOut vert_out;
	vert_out.pos = mul(float4(vert_in.pos.xyz, 1.0), ViewProj);
	vert_out.uv  = vert_in.uv;
	return vert_out;
}

float4 PSNV12(VertInOut vert_in) : TARGET
{
	float y = image.Sample(def_sampler, vert_in.uv).x;
	float2 cbcr = image1.Sample(def_sampler, vert_in.uv).xy;
	float3 yuv = clamp(float3(y, cbcr), color_range_min, color_range_max);
	return float4(dot(color_vec0.xyz, yuv) + color_vec0.w,
	              dot(color_vec1.xyz, yuv) + color_vec1.w,
	              dot(color_vec2.xyz, yuv) + color_vec2.w,
	              1.0);
}

technique Draw
{
	pass
	{
		vertex_shader = VSDefault(vert_in);
		pixel_shader  = PSNV12(vert_in);
	}
}
)";

struct GpuSource {
    obs_source_t* source = nullptr;

    // OBS graphics objects (created and destroyed inside obs_enter_graphics).
    gs_effect_t* effect = nullptr;
    gs_texture_t* tex_y = nullptr;
    gs_texture_t* tex_uv = nullptr;
    vec4 color_vec[3]{};
    float range_min[3]{};
    float range_max[3]{};
    bool graphics_ok = false;

    // OBS's own D3D11 device; the ring textures are opened on it.
    ComPtr<ID3D11Device1> device;
    ComPtr<ID3D11DeviceContext> context;
    ID3D11Texture2D* target = nullptr;  // owned by tex_y
    uint32_t width = kDefaultWidth;      // size of tex_y/tex_uv once created
    uint32_t height = kDefaultHeight;

    // Producer attachment.
    HANDLE mapping = nullptr;
    const transport::ControlBlock* control = nullptr;
    HANDLE producer = nullptr;
    gpu_ring::ProducerSession session{};
    ComPtr<ID3D11Texture2D> slots[transport::kSlotCount];
    ComPtr<IDXGIKeyedMutex> mutexes[transport::kSlotCount];
    uint64_t producer_keys[transport::kSlotCount]{};
    uint64_t consumer_keys[transport::kSlotCount]{};
    bool attached = false;
    uint64_t taken[transport::kSlotCount]{};  // per slot: sequence last handed back
    uint64_t last_shown = 0;
    bool have_frame = false;
    uint32_t retry_countdown = 0;
    uint32_t attach_backoff = 0;
    gpu_ring::ProducerSession refused{};          // last session we logged a refusal for
    gpu_ring::ProducerSession refused_for_good{};  // a session that can never work here

    // Counters reported when a session ends (never per frame).
    uint64_t shown = 0;
    uint64_t passed_over = 0;
    uint64_t acquire_misses = 0;
};

void DropSlots(GpuSource& s) {
    for (uint32_t i = 0; i < transport::kSlotCount; ++i) {
        s.mutexes[i].Reset();
        s.slots[i].Reset();
    }
    s.attached = false;
    s.have_frame = false;
    for (uint64_t& sequence : s.taken) sequence = 0;
    s.last_shown = 0;
    s.session = {};
}

void Detach(GpuSource& s, const char* why) {
    if (s.attached) {
        blog(LOG_INFO,
             "[iphone-gpu-source] receiver session ended (%s): shown=%llu passed_over=%llu "
             "acquire_misses=%llu",
             why, static_cast<unsigned long long>(s.shown),
             static_cast<unsigned long long>(s.passed_over),
             static_cast<unsigned long long>(s.acquire_misses));
    }
    DropSlots(s);
    if (s.producer) CloseHandle(s.producer);
    s.producer = nullptr;
    if (s.control) UnmapViewOfFile(s.control);
    s.control = nullptr;
    if (s.mapping) CloseHandle(s.mapping);
    s.mapping = nullptr;
    s.shown = s.passed_over = s.acquire_misses = 0;
}

bool OpenMapping(GpuSource& s) {
    s.mapping = OpenFileMappingW(FILE_MAP_READ, FALSE, transport::kControlMappingName);
    if (!s.mapping) return false;
    s.control = static_cast<const transport::ControlBlock*>(
        MapViewOfFile(s.mapping, FILE_MAP_READ, 0, 0, sizeof(transport::ControlBlock)));
    if (!s.control) {
        CloseHandle(s.mapping);
        s.mapping = nullptr;
        return false;
    }
    return true;
}

bool SameAdapter(GpuSource& s, const transport::ControlBlock& block) {
    ComPtr<IDXGIDevice> dxgi_device;
    ComPtr<IDXGIAdapter> adapter;
    DXGI_ADAPTER_DESC desc{};
    if (FAILED(s.device.As(&dxgi_device)) || FAILED(dxgi_device->GetAdapter(&adapter)) ||
        FAILED(adapter->GetDesc(&desc))) {
        return false;
    }
    return static_cast<int32_t>(desc.AdapterLuid.LowPart) == block.adapter.low_part &&
        desc.AdapterLuid.HighPart == block.adapter.high_part;
}

enum class Refusal { Retry, ForGood };

// Logs once per producer session. Refusal::ForGood is for reasons that cannot
// change while this session lasts (another GPU, wrong texture format); every
// other failure may pass (the receiver rebuilding its ring, a brief D3D error),
// so the caller retries it.
void RefuseOnce(GpuSource& s, const gpu_ring::ProducerSession& published, const char* why,
                long code, Refusal kind = Refusal::Retry) {
    if (kind == Refusal::ForGood) s.refused_for_good = published;
    if (gpu_ring::SameSession(s.refused, published)) return;
    s.refused = published;
    blog(LOG_WARNING, "[iphone-gpu-source] cannot use receiver ring (pid %lu, generation %lu): %s "
                      "(0x%08lX)%s",
         static_cast<unsigned long>(published.pid), static_cast<unsigned long>(published.generation),
         why, static_cast<unsigned long>(code), kind == Refusal::Retry ? "; retrying" : "");
}

// Makes tex_y/tex_uv the ring's size. A size change drops the shown picture:
// CopyResource needs the same size, so it waits for the new ring's first frame.
bool EnsureTarget(GpuSource& s, uint32_t width, uint32_t height) {
    if (s.tex_y && s.width == width && s.height == height) return true;
    s.target = nullptr;
    s.have_frame = false;
    if (s.tex_y) gs_texture_destroy(s.tex_y);
    if (s.tex_uv) gs_texture_destroy(s.tex_uv);
    s.tex_y = nullptr;
    s.tex_uv = nullptr;
    if (!gs_texture_create_nv12(&s.tex_y, &s.tex_uv, width, height, 0)) return false;
    // Both planes must be views of one NV12 resource, or CopyResource from
    // the ring texture is invalid.
    s.target = static_cast<ID3D11Texture2D*>(gs_texture_get_obj(s.tex_y));
    if (!s.target || s.target != gs_texture_get_obj(s.tex_uv)) {
        s.target = nullptr;
        return false;
    }
    s.width = width;
    s.height = height;
    return true;
}

// Opens the producer's four textures on OBS's device. Leaves s detached on any
// failure; the next tick retries.
void Attach(GpuSource& s, const gpu_ring::ProducerSession& published) {
    // A reconnect replaces the ring: keep showing the last picture (it lives in
    // tex_y/tex_uv, not in the ring) until the new session's first frame.
    const bool keep_picture = s.have_frame;
    DropSlots(s);
    if (s.producer) CloseHandle(s.producer);
    s.producer = OpenProcess(PROCESS_DUP_HANDLE | SYNCHRONIZE, FALSE, published.pid);
    if (!s.producer) {
        const DWORD error = GetLastError();
        RefuseOnce(s, published,
                   error == ERROR_ACCESS_DENIED
                       ? "OpenProcess denied: is receiver.exe running as administrator and OBS "
                         "not? Run both the same way"
                       : "OpenProcess failed",
                   static_cast<long>(error));
        return;
    }
    const transport::ControlBlock& block = *s.control;
    if (!SameAdapter(s, block)) {
        RefuseOnce(s, published, "OBS renders on a different GPU than the receiver decodes on", 0,
                   Refusal::ForGood);
        return;
    }
    for (uint32_t i = 0; i < transport::kSlotCount; ++i) {
        const transport::FrameSlot& slot = block.slots[i];
        HANDLE local = nullptr;
        if (!DuplicateHandle(s.producer, reinterpret_cast<HANDLE>(static_cast<uintptr_t>(
                                 slot.shared_texture_handle)),
                             GetCurrentProcess(), &local, 0, FALSE, DUPLICATE_SAME_ACCESS)) {
            RefuseOnce(s, published, "DuplicateHandle failed", static_cast<long>(GetLastError()));
            DropSlots(s);
            return;
        }
        HRESULT hr = s.device->OpenSharedResource1(local, __uuidof(ID3D11Texture2D),
                                                   reinterpret_cast<void**>(s.slots[i].GetAddressOf()));
        CloseHandle(local);
        if (FAILED(hr)) {
            RefuseOnce(s, published, "OpenSharedResource1 failed", hr);
            DropSlots(s);
            return;
        }
        D3D11_TEXTURE2D_DESC desc{};
        s.slots[i]->GetDesc(&desc);
        if (desc.Width != block.width || desc.Height != block.height || desc.Format != DXGI_FORMAT_NV12 ||
            desc.MipLevels != 1 || desc.ArraySize != 1) {
            RefuseOnce(s, published, "ring texture is not the ring's size in NV12", 0, Refusal::ForGood);
            DropSlots(s);
            return;
        }
        hr = s.slots[i].As(&s.mutexes[i]);
        if (FAILED(hr)) {
            RefuseOnce(s, published, "ring texture has no keyed mutex", hr, Refusal::ForGood);
            DropSlots(s);
            return;
        }
        s.producer_keys[i] = slot.producer_key;
        s.consumer_keys[i] = slot.consumer_key;
    }
    // The producer may have re-created the ring while we opened it.
    MemoryBarrier();
    const gpu_ring::ProducerSession now{block.producer_pid, block.generation};
    if (!transport::valid(block) || !gpu_ring::SameSession(published, now)) {
        DropSlots(s);
        return;
    }
    // A ring of another size (the phone changed preset or orientation) cannot
    // be copied into the old picture: show nothing until its first frame.
    const bool resized = s.width != block.width || s.height != block.height;
    if (!EnsureTarget(s, block.width, block.height)) {
        RefuseOnce(s, published, "OBS cannot create an NV12 texture of the ring's size", 0);
        DropSlots(s);
        return;
    }
    s.session = published;
    s.attached = true;
    s.have_frame = keep_picture && !resized;
    s.refused = {};
    // Frames already in the ring may be from long before OBS attached: hand
    // them back unshown and start with the next one the receiver publishes.
    uint64_t sequences[transport::kSlotCount];
    for (uint32_t i = 0; i < transport::kSlotCount; ++i) {
        sequences[i] = *reinterpret_cast<const volatile uint64_t*>(&block.slots[i].sequence);
    }
    s.last_shown = gpu_ring::NewestSequence(sequences, transport::kSlotCount);
    blog(LOG_INFO, "[iphone-gpu-source] attached to receiver ring (pid %lu, generation %lu)",
         static_cast<unsigned long>(published.pid), static_cast<unsigned long>(published.generation));
}

// One OBS frame: make sure we follow the live producer, hand back every ready
// slot, and copy the newest one into tex_y/tex_uv.
void Update(GpuSource& s) {
    if (!s.graphics_ok) return;

    if (!s.control) {
        if (s.retry_countdown > 0) {
            --s.retry_countdown;
            return;
        }
        s.retry_countdown = kAttachRetryTicks;
        if (!OpenMapping(s)) return;
    }
    if (s.producer && WaitForSingleObject(s.producer, 0) == WAIT_OBJECT_0) {
        Detach(s, "receiver exited");
        return;
    }

    const transport::ControlBlock& block = *s.control;
    if (!transport::valid(block)) {
        // Between generations, or never initialised: keep the mapping and wait.
        if (s.attached) DropSlots(s);
        return;
    }
    MemoryBarrier();
    const gpu_ring::ProducerSession published{block.producer_pid, block.generation};
    if (!s.attached || !gpu_ring::SameSession(s.session, published)) {
        if (gpu_ring::SameSession(s.refused_for_good, published)) return;
        // Retry a failed attach about twice a second, not every OBS frame.
        if (s.attach_backoff > 0) {
            --s.attach_backoff;
            return;
        }
        Attach(s, published);
        if (!s.attached) {
            s.attach_backoff = kAttachRetryTicks;
            return;
        }
    }

    uint64_t sequences[transport::kSlotCount];
    for (uint32_t i = 0; i < transport::kSlotCount; ++i) {
        sequences[i] = *reinterpret_cast<const volatile uint64_t*>(&block.slots[i].sequence);
    }
    MemoryBarrier();
    const gpu_ring::DrainPlan plan = gpu_ring::PlanDrain(sequences, s.taken, transport::kSlotCount,
                                                         s.last_shown);
    if (plan.ready_mask == 0) return;

    for (uint32_t i = 0; i < transport::kSlotCount; ++i) {
        if ((plan.ready_mask & (1u << i)) == 0) continue;
        // Timeout 0: never stall OBS's render thread on the receiver.
        const HRESULT hr = s.mutexes[i]->AcquireSync(s.consumer_keys[i], 0);
        if (hr != S_OK) {
            ++s.acquire_misses;  // still ready: retried next OBS frame
            continue;
        }
        if (static_cast<int>(i) == plan.newest_slot && s.target) {
            s.context->CopyResource(s.target, s.slots[i].Get());
            s.have_frame = true;
            s.last_shown = sequences[i];
            ++s.shown;
        } else {
            ++s.passed_over;
        }
        s.mutexes[i]->ReleaseSync(s.producer_keys[i]);
        s.taken[i] = sequences[i];
    }
}

const char* GetName(void*) { return "iPhone 4K60 (GPU)"; }

void Destroy(void* data) {
    auto* s = static_cast<GpuSource*>(data);
    if (!s) return;
    obs_enter_graphics();
    Detach(*s, "source removed");
    s->target = nullptr;
    s->context.Reset();
    s->device.Reset();
    if (s->tex_y) gs_texture_destroy(s->tex_y);
    if (s->tex_uv) gs_texture_destroy(s->tex_uv);
    if (s->effect) gs_effect_destroy(s->effect);
    obs_leave_graphics();
    delete s;
}

bool InitGraphics(GpuSource& s) {
    if (gs_get_device_type() != GS_DEVICE_DIRECT3D_11) {
        blog(LOG_WARNING, "[iphone-gpu-source] needs OBS running on Direct3D 11");
        return false;
    }
    auto* raw_device = static_cast<ID3D11Device*>(gs_get_device_obj());
    if (!raw_device || FAILED(raw_device->QueryInterface(__uuidof(ID3D11Device1),
                                                         reinterpret_cast<void**>(s.device.GetAddressOf())))) {
        blog(LOG_WARNING, "[iphone-gpu-source] no ID3D11Device1 from OBS");
        return false;
    }
    s.device->GetImmediateContext(s.context.GetAddressOf());
    // The NV12 textures are made at the ring's size when the source attaches
    // (EnsureTarget); check now that this GPU can make one at all.
    if (!gs_nv12_available() || !EnsureTarget(s, kDefaultWidth, kDefaultHeight)) {
        blog(LOG_WARNING, "[iphone-gpu-source] OBS cannot create a single-resource NV12 texture on this GPU");
        return false;
    }
    char* error = nullptr;
    s.effect = gs_effect_create(kEffect, "iphone_gpu_source_nv12.effect", &error);
    if (!s.effect) {
        blog(LOG_ERROR, "[iphone-gpu-source] shader failed: %s", error ? error : "(no detail)");
        bfree(error);
        return false;
    }
    bfree(error);
    // The iPhone app captures 8-bit 420v (video range) with HDR off, which
    // VideoToolbox tags BT.709.
    float matrix[16];
    if (!video_format_get_parameters_for_format(VIDEO_CS_709, VIDEO_RANGE_PARTIAL, VIDEO_FORMAT_NV12,
                                                matrix, s.range_min, s.range_max)) {
        return false;
    }
    for (int row = 0; row < 3; ++row) {
        vec4_set(&s.color_vec[row], matrix[row * 4 + 0], matrix[row * 4 + 1], matrix[row * 4 + 2],
                 matrix[row * 4 + 3]);
    }
    return true;
}

void* Create(obs_data_t*, obs_source_t* source) {
    auto* s = new (std::nothrow) GpuSource();
    if (!s) return nullptr;
    s->source = source;
    obs_enter_graphics();
    s->graphics_ok = InitGraphics(*s);
    obs_leave_graphics();
    return s;
}

uint32_t GetWidth(void* data) { return data ? static_cast<GpuSource*>(data)->width : kDefaultWidth; }
uint32_t GetHeight(void* data) { return data ? static_cast<GpuSource*>(data)->height : kDefaultHeight; }

// video_tick runs once per OBS frame on the graphics thread, before anything
// renders, and also while the source is hidden, so the ring keeps draining.
void Tick(void* data, float) {
    auto* s = static_cast<GpuSource*>(data);
    obs_enter_graphics();
    Update(*s);
    obs_leave_graphics();
}

void Render(void* data, gs_effect_t*) {
    auto* s = static_cast<GpuSource*>(data);
    if (!s->graphics_ok || !s->have_frame) return;
    gs_effect_set_texture(gs_effect_get_param_by_name(s->effect, "image"), s->tex_y);
    gs_effect_set_texture(gs_effect_get_param_by_name(s->effect, "image1"), s->tex_uv);
    gs_effect_set_vec4(gs_effect_get_param_by_name(s->effect, "color_vec0"), &s->color_vec[0]);
    gs_effect_set_vec4(gs_effect_get_param_by_name(s->effect, "color_vec1"), &s->color_vec[1]);
    gs_effect_set_vec4(gs_effect_get_param_by_name(s->effect, "color_vec2"), &s->color_vec[2]);
    gs_effect_set_val(gs_effect_get_param_by_name(s->effect, "color_range_min"), s->range_min,
                      sizeof(s->range_min));
    gs_effect_set_val(gs_effect_get_param_by_name(s->effect, "color_range_max"), s->range_max,
                      sizeof(s->range_max));
    while (gs_effect_loop(s->effect, "Draw")) {
        gs_draw_sprite(s->tex_y, 0, s->width, s->height);
    }
}

}  // namespace

bool obs_module_load(void) {
    static obs_source_info info{};
    info.id = "iphone_gpu_ring_source";
    info.type = OBS_SOURCE_TYPE_INPUT;
    info.output_flags = OBS_SOURCE_VIDEO | OBS_SOURCE_CUSTOM_DRAW | OBS_SOURCE_DO_NOT_DUPLICATE;
    info.get_name = GetName;
    info.create = Create;
    info.destroy = Destroy;
    info.get_width = GetWidth;
    info.get_height = GetHeight;
    info.video_tick = Tick;
    info.video_render = Render;
    info.icon_type = OBS_ICON_TYPE_CAMERA;
    obs_register_source(&info);
    blog(LOG_INFO, "[iphone-gpu-source] loaded; start receiver.exe --gpu-ring");
    return true;
}
