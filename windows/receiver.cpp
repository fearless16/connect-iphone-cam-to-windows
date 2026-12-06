// receiver.exe: finds the iPhone (usbmux over USB, Personal Hotspot fallback,
// --host direct TCP, or --wifi Bonjour discovery), validates every protocol
// packet, gates on HEVC decoder-join points, and relays the still-compressed
// stream to OBS as MPEG-TS on udp://127.0.0.1:12346, or with --obs-tcp on
// tcp://127.0.0.1:12346 (drops frames instead of queueing them when OBS
// stops reading). --gpu-ring decodes with D3D11VA into a shared GPU ring that
// the OBS source in windows/obs_gpu_source/ shows without a Media Source.
// Build: scripts/build_receiver_msys2.sh (mirrors the CI windows job).

#include <cstdio>
#include <cstdarg>
#include <io.h>
#include <algorithm>
#include <cstdint>
#include <cstring>
#include <vector>
#include <chrono>
#include <thread>
#include <string>
#include <atomic>
#include <cwchar>
#include <cstdlib>
#include <mutex>
#include <optional>
#include <winsock2.h>
#include <ws2tcpip.h>
#include <iphlpapi.h>
#include <windows.h>
#include <windns.h>

#include "crash_report.h"
#include "gpu_frame_publisher.h"
#include "hevc_access_unit.h"
#include "obs_output.h"
#include "read_deadline.h"
#include "receiver_log.h"
#include "stream_timing.h"
#include "transport_failover.h"
#include "wifi_discovery.h"

#include "stream_protocol.h"   // from ../protocol
#include <usbmuxd.h>

extern "C" {
#include <libavcodec/avcodec.h>
#include <libavformat/avformat.h>
#include <libavutil/error.h>
#include <libavutil/avutil.h>
#include <libavutil/dict.h>
#include <libavutil/hwcontext.h>
#include <libavutil/pixdesc.h>
#include <libavutil/pixfmt.h>
}

#define DEVICE_PORT 12345u
// iPhone Personal Hotspot gateway, used when no Apple adapter is detected.
static constexpr const char* kPersonalHotspotGateway = "172.20.10.1";
// Set by the console control handler (Ctrl+C, Ctrl+Break, window close).
static std::atomic<bool> g_stopRequested{false};
// Signalled by main after the relay has closed and Winsock is cleaned up. The
// close-window handler waits on it, because Windows ends the process as soon
// as that handler returns.
static HANDLE g_stoppedEvent = nullptr;
static constexpr DWORD kCloseWaitMs = 4'000;

struct DecodeTelemetry {
    bool d3d11_requested = false;
    bool first_frame_reported = false;
    uint64_t d3d11_frames = 0;
    uint64_t software_frames = 0;
    uint64_t gpu_backpressure_drops = 0;
};

static AVPixelFormat select_d3d11_format(AVCodecContext*, const AVPixelFormat* formats) {
    for (const AVPixelFormat* format = formats; *format != AV_PIX_FMT_NONE; ++format) {
        if (*format == AV_PIX_FMT_D3D11) return *format;
    }
    log_line(stderr, "WARN: HEVC decoder did not offer D3D11 output; using software decode\n");
    return formats[0];
}

// IPv4 adapters with their gateways, in `storage`. Returns nullptr on failure.
// The list can grow between calls, so retry a few times on ERROR_BUFFER_OVERFLOW.
static IP_ADAPTER_ADDRESSES* read_ipv4_adapters(std::vector<uint8_t>& storage) {
    ULONG bytes = 16 * 1024;
    for (int attempt = 0; attempt < 3; ++attempt) {
        storage.resize(bytes);
        auto* adapters = reinterpret_cast<IP_ADAPTER_ADDRESSES*>(storage.data());
        const ULONG status = GetAdaptersAddresses(AF_INET, GAA_FLAG_INCLUDE_GATEWAYS,
                                                  nullptr, adapters, &bytes);
        if (status == NO_ERROR) return adapters;
        if (status != ERROR_BUFFER_OVERFLOW) return nullptr;
    }
    return nullptr;
}

// The iPhone USB network adapter (Apple Mobile Device Ethernet).
static bool is_apple_adapter(const IP_ADAPTER_ADDRESSES* adapter) {
    const wchar_t* name = adapter->FriendlyName ? adapter->FriendlyName : L"";
    const wchar_t* description = adapter->Description ? adapter->Description : L"";
    return wcsstr(name, L"Apple") || wcsstr(description, L"Apple");
}

// Windows can prefer an unrelated Wi-Fi default route when both Wi-Fi and the
// iPhone USB-tether adapter have the same metric. Bind explicitly to the IPv4
// address on the Apple adapter whose gateway is the requested iPhone host.
static bool bind_iphone_usb_interface(SOCKET socket, const char* host) {
    IN_ADDR requestedHost{};
    if (InetPtonA(AF_INET, host, &requestedHost) != 1) return false;

    std::vector<uint8_t> storage;
    IP_ADAPTER_ADDRESSES* adapters = read_ipv4_adapters(storage);
    if (!adapters) return false;

    for (auto* adapter = adapters; adapter; adapter = adapter->Next) {
        if (!is_apple_adapter(adapter)) continue;

        bool gatewayMatches = false;
        for (auto* gateway = adapter->FirstGatewayAddress; gateway; gateway = gateway->Next) {
            if (gateway->Address.lpSockaddr->sa_family != AF_INET) continue;
            const auto* address = reinterpret_cast<const sockaddr_in*>(gateway->Address.lpSockaddr);
            if (address->sin_addr.S_un.S_addr == requestedHost.S_un.S_addr) {
                gatewayMatches = true;
                break;
            }
        }
        if (!gatewayMatches) continue;

        for (auto* unicast = adapter->FirstUnicastAddress; unicast; unicast = unicast->Next) {
            if (unicast->Address.lpSockaddr->sa_family != AF_INET) continue;
            const auto* local = reinterpret_cast<const sockaddr_in*>(unicast->Address.lpSockaddr);
            if (::bind(socket, reinterpret_cast<const sockaddr*>(local), sizeof(*local)) == 0) {
                char address[INET_ADDRSTRLEN]{};
                InetNtopA(AF_INET, &local->sin_addr, address, sizeof(address));
                log_line(stdout, "INFO: bound iPhone USB network source=%s\n", address);
                return true;
            }
            return false;
        }
    }
    return false;
}

static constexpr long kConnectTimeoutMs = 2'000;
static constexpr long kUsbmuxdProbeTimeoutMs = 300;

static bool finish_nonblocking_connect(SOCKET socket, long timeoutMs = kConnectTimeoutMs) {
    fd_set writable{};
    fd_set exceptional{};
    FD_SET(socket, &writable);
    FD_SET(socket, &exceptional);
    timeval timeout{};
    timeout.tv_sec = timeoutMs / 1'000;
    timeout.tv_usec = (timeoutMs % 1'000) * 1'000;
    const int selected = select(0, nullptr, &writable, &exceptional, &timeout);
    if (selected <= 0) return false;

    int soError = 0;
    int soErrorSize = sizeof(soError);
    return getsockopt(socket, SOL_SOCKET, SO_ERROR,
                      reinterpret_cast<char*>(&soError), &soErrorSize) == 0 && soError == 0;
}

static SOCKET connect_tcp(const char* host, bool requireUsbInterface, unsigned portNumber = DEVICE_PORT) {
    addrinfo hints{};
    hints.ai_family = AF_UNSPEC;
    hints.ai_socktype = SOCK_STREAM;
    char port[6]{};
    std::snprintf(port, sizeof(port), "%u", portNumber);
    addrinfo* results = nullptr;
    if (getaddrinfo(host, port, &hints, &results) != 0) return INVALID_SOCKET;
    SOCKET socket = INVALID_SOCKET;
    for (addrinfo* item = results; item; item = item->ai_next) {
        SOCKET candidate = ::socket(item->ai_family, item->ai_socktype, item->ai_protocol);
        if (candidate == INVALID_SOCKET) continue;
        // A local USB forwarder (for example go-ios) listens on loopback and
        // already owns the Apple-device leg. Do not bind that connection to
        // the Personal Hotspot adapter; doing so makes localhost forwarding
        // impossible and unnecessarily couples the fallback to tethering.
        const bool loopbackForward = item->ai_family == AF_INET &&
            ntohl(reinterpret_cast<const sockaddr_in*>(item->ai_addr)->sin_addr.s_addr) == INADDR_LOOPBACK;
        if (requireUsbInterface && !loopbackForward &&
            (item->ai_family != AF_INET || !bind_iphone_usb_interface(candidate, host))) {
            closesocket(candidate);
            continue;
        }
        u_long nonBlocking = 1;
        if (ioctlsocket(candidate, FIONBIO, &nonBlocking) != 0) {
            closesocket(candidate);
            continue;
        }
        const int connected = ::connect(candidate, item->ai_addr, static_cast<int>(item->ai_addrlen));
        const int connectError = connected == 0 ? 0 : WSAGetLastError();
        const bool established = connected == 0 ||
            ((connectError == WSAEWOULDBLOCK || connectError == WSAEINPROGRESS ||
              connectError == WSAEALREADY) && finish_nonblocking_connect(candidate));
        if (established) {
            nonBlocking = 0;
            if (ioctlsocket(candidate, FIONBIO, &nonBlocking) != 0) {
                closesocket(candidate);
                continue;
            }
            socket = candidate;
            break;
        }
        closesocket(candidate);
    }
    freeaddrinfo(results);
    if (socket != INVALID_SOCKET) {
        if (requireUsbInterface) {
            log_line(stdout, "INFO: connected to iPhone USB network at %s:%u\n", host, portNumber);
        } else {
            log_line(stdout, "INFO: connected to iPhone at %s:%u (direct TCP)\n", host, portNumber);
        }
    }
    return socket;
}

static std::string discover_iphone_usb_host() {
    std::vector<uint8_t> storage;
    IP_ADAPTER_ADDRESSES* adapters = read_ipv4_adapters(storage);
    if (!adapters) return {};

    for (auto* adapter = adapters; adapter; adapter = adapter->Next) {
        if (!is_apple_adapter(adapter)) continue;
        for (auto* gateway = adapter->FirstGatewayAddress; gateway; gateway = gateway->Next) {
            if (gateway->Address.lpSockaddr->sa_family != AF_INET) continue;
            char host[INET_ADDRSTRLEN]{};
            const auto* address = reinterpret_cast<const sockaddr_in*>(gateway->Address.lpSockaddr);
            if (InetNtopA(AF_INET, &address->sin_addr, host, sizeof(host))) return host;
        }
    }
    return {};
}

// False when Apple's USB service is down. libusbmuxd spends about 5 s finding
// that out; a loopback connect that is going to work finishes at once.
static bool usbmuxd_answers() {
    const char* custom = std::getenv("USBMUXD_SOCKET_ADDRESS");
    if (custom && *custom) return true;  // not the default endpoint: let libusbmuxd decide
    const SOCKET probe = ::socket(AF_INET, SOCK_STREAM, IPPROTO_TCP);
    if (probe == INVALID_SOCKET) return true;
    sockaddr_in address{};
    address.sin_family = AF_INET;
    address.sin_port = htons(27015);
    address.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
    u_long nonBlocking = 1;
    bool answers = true;
    if (ioctlsocket(probe, FIONBIO, &nonBlocking) == 0 &&
        ::connect(probe, reinterpret_cast<const sockaddr*>(&address), sizeof(address)) != 0) {
        answers = WSAGetLastError() == WSAEWOULDBLOCK &&
            finish_nonblocking_connect(probe, kUsbmuxdProbeTimeoutMs);
    }
    closesocket(probe);
    return answers;
}

static SOCKET connect_to_device(const char* host, bool directTcp) {
    if (directTcp) {
        if (*host == '\0') return INVALID_SOCKET;  // Wi-Fi discovery found nothing
        const SOCKET direct = connect_tcp(host, false);
        if (direct == INVALID_SOCKET) {
            log_line(stderr, "WARN: direct TCP connect to %s:%u failed\n", host, DEVICE_PORT);
        }
        return direct;
    }
    // Native Apple Mobile Device Service/usbmux is the preferred USB path.
    // It does not rely on iPhone Personal Hotspot exposing an inbound port.
    usbmuxd_device_info_t *list = nullptr;
    const int count = usbmuxd_answers() ? usbmuxd_get_device_list(&list) : 0;
    // With several Apple devices on USB, IPHONE_CAMERA_UDID picks one; without
    // it the first USB device is used and the others are listed once.
    const char* wantedUdid = std::getenv("IPHONE_CAMERA_UDID");
    if (wantedUdid && *wantedUdid == '\0') wantedUdid = nullptr;
    const usbmuxd_device_info_t* usbDevice = nullptr;
    int usbDeviceCount = 0;
    for (int index = 0; index < count; ++index) {
        if (list[index].conn_type != CONNECTION_TYPE_USB) continue;
        ++usbDeviceCount;
        const bool wanted = wantedUdid ? std::strcmp(list[index].udid, wantedUdid) == 0 : usbDevice == nullptr;
        if (wanted && usbDevice == nullptr) usbDevice = &list[index];
    }
    static bool listedDevices = false;
    if (usbDeviceCount > 1 && !wantedUdid && !listedDevices) {
        listedDevices = true;
        for (int index = 0; index < count; ++index) {
            if (list[index].conn_type == CONNECTION_TYPE_USB) {
                log_line(stdout, "INFO: USB Apple device udid=%s\n", list[index].udid);
            }
        }
        log_line(stdout, "INFO: %d Apple devices on USB; using the first. Set IPHONE_CAMERA_UDID to choose.\n",
               usbDeviceCount);
    }
    static bool warnedMissingUdid = false;  // once, not on every 1 s retry
    if (wantedUdid && usbDevice == nullptr && usbDeviceCount > 0 && !warnedMissingUdid) {
        warnedMissingUdid = true;
        log_line(stderr, "WARN: no USB device with IPHONE_CAMERA_UDID=%s\n", wantedUdid);
    }
    if (usbDevice != nullptr) {
        const int device_handle = static_cast<int>(usbDevice->handle);
        log_line(stdout, "INFO: device_handle=%d udid=%s\n", device_handle, usbDevice->udid);
        int fd = usbmuxd_connect(device_handle, DEVICE_PORT);
        if (list != nullptr) usbmuxd_device_list_free(&list);
        if (fd >= 0) {
            log_line(stdout, "INFO: connected fd=%d\n", fd);
            // libusbmuxd exposes a legacy int descriptor. Preserve the full-width
            // SOCKET type for all Winsock calls after this compatibility boundary.
            return static_cast<SOCKET>(fd);
        }
        log_line(stderr, "WARN: usbmuxd_connect failed; trying USB network fallback\n");
    } else if (list != nullptr) {
        usbmuxd_device_list_free(&list);
    }

    // Personal Hotspot over USB remains a useful fallback when AMDS has not
    // enumerated the device yet.
    const SOCKET tcpSocket = connect_tcp(host, true);
    if (tcpSocket != INVALID_SOCKET) return tcpSocket;
    log_line(stderr, "ERROR: no iPhone USB transport available (AMDS/usbmux or USB network)\n");
    return INVALID_SOCKET;
}

// Limits for one logical read. A phone that is merely idle (no frame to send
// yet) must not be treated like a stalled mid-packet transfer.
static constexpr long kHeaderIdleTimeoutMs = 15'000;
static constexpr long kPayloadTimeoutMs = 5'000;
// A payload read ends after its timeout without a byte (above, or the failover
// stall timeout below), not after that much time in total. A 1-2 MB 4K
// keyframe over Wi-Fi can take longer than 2 s in all while it keeps arriving.
// This cap still ends a frame that only trickles in.
static constexpr long kPayloadCapMs = 10'000;
// With a standby transport (default mode) a silent link costs live video, and
// reconnecting to a phone that is merely idle costs nothing. The phone sends a
// frame every 17-33 ms while it streams.
static constexpr long kFailoverFirstFrameTimeoutMs = 4'000;
static constexpr long kFailoverStallTimeoutMs = 2'000;
// Longest single select(); keeps Ctrl+C responsive without busy-waiting.
static constexpr long kWaitSliceMs = 250;

static int64_t steady_now_ms() {
    return static_cast<int64_t>(std::chrono::duration_cast<std::chrono::milliseconds>(
        std::chrono::steady_clock::now().time_since_epoch()).count());
}

// A deadline that ends a read after idleMs without a byte, or capMs in total.
static read_deadline::ReadDeadline read_deadline_ms(long idleMs, long capMs) {
    return read_deadline::ReadDeadline(steady_now_ms(), idleMs, capMs);
}

// Blocking read-until-full with a deadline and a stop check. Every recv that
// returns bytes extends the deadline (read_deadline.h).
static bool read_exact(SOCKET fd, uint8_t *buf, size_t n, const char *part,
                       read_deadline::ReadDeadline deadline, bool* timedOut = nullptr) {
    size_t got = 0;
    while (got < n) {
        if (g_stopRequested.load()) return false;
        // Wait before each read instead of imposing a short receive timeout
        // option on the socket. A 4K HEVC packet can be large, and a brief USB scheduling
        // stall must not be treated as a broken iPhone connection.
        fd_set readable{};
        FD_SET(fd, &readable);
        const int64_t now = steady_now_ms();
        if (deadline.Expired(now)) {
            log_line(stderr, "WARN: timed out waiting for %s\n", part);
            if (timedOut) *timedOut = true;
            return false;
        }
        const long sliceMs = static_cast<long>(std::min<int64_t>(deadline.RemainingMs(now), kWaitSliceMs));
        timeval timeout{};
        timeout.tv_sec = sliceMs / 1'000;
        timeout.tv_usec = (sliceMs % 1'000) * 1'000;
        const int ready = select(0, &readable, nullptr, nullptr, &timeout);
        if (ready == 0) continue;  // slice elapsed; the loop head enforces the deadline

        if (ready < 0) {
            log_line(stderr, "ERROR: select %s failed: WSA=%d\n", part, WSAGetLastError());
            return false;
        }
        int r = recv(fd, reinterpret_cast<char *>(buf + got),
                     static_cast<int>(n - got), 0);
        if (r <= 0) {
            // libusbmuxd may expose a non-blocking socket. That condition is
            // not a disconnect: wait again until this logical read's deadline.
            const int socketError = WSAGetLastError();
            if (r == SOCKET_ERROR && socketError == WSAEWOULDBLOCK) {
                continue;
            }
            if (r == 0) {
                log_line(stderr, "ERROR: iPhone closed connection while reading %s (%zu/%zu bytes)\n", part, got, n);
            } else {
                log_line(stderr, "ERROR: recv %s failed: WSA=%d\n", part, socketError);
            }
            return false;
        }
        got += static_cast<size_t>(r);
        deadline.OnProgress(steady_now_ms());
    }
    return true;
}

static AVCodecContext *init_decoder(DecodeTelemetry &telemetry) {
    const AVCodec *codec = avcodec_find_decoder(AV_CODEC_ID_HEVC);
    if (!codec) { log_line(stderr, "ERROR: HEVC decoder not found\n"); return nullptr; }
    AVCodecContext *ctx = avcodec_alloc_context3(codec);
    if (!ctx) { log_line(stderr, "ERROR: avcodec_alloc_context3 failed\n"); return nullptr; }

    // D3D11VA hardware acceleration.
    AVBufferRef *hw = nullptr;
    if (av_hwdevice_ctx_create(&hw, AV_HWDEVICE_TYPE_D3D11VA, nullptr, nullptr, 0) == 0) {
        telemetry.d3d11_requested = true;
        ctx->hw_device_ctx = av_buffer_ref(hw);
        ctx->get_format = select_d3d11_format;
        av_buffer_unref(&hw);
        log_line(stdout, "INFO: D3D11VA requested\n");
    } else {
        log_line(stdout, "WARN: D3D11VA unavailable, falling back to software\n");
    }

    if (avcodec_open2(ctx, codec, nullptr) < 0) {
        log_line(stderr, "ERROR: avcodec_open2 failed\n");
        avcodec_free_context(&ctx);
        return nullptr;
    }
    log_line(stdout, "INFO: HEVC decoder ready\n");
    return ctx;
}

static int drain_decoder(AVCodecContext *decoder, AVFrame *frame, uint64_t &decoded,
                         DecodeTelemetry &telemetry, GpuFramePublisher &publisher,
                         uint64_t fallback_timestamp_us) {
    for (;;) {
        const int status = avcodec_receive_frame(decoder, frame);
        if (status == 0) {
            ++decoded;
            if (frame->format == AV_PIX_FMT_D3D11) {
                ++telemetry.d3d11_frames;
                if (!telemetry.first_frame_reported) {
                    telemetry.first_frame_reported = true;
                    log_line(stdout, "INFO: verified GPU decode: D3D11 NV12 surface %dx%d\n",
                           frame->width, frame->height);
                }
                const uint64_t timestamp_us = frame->best_effort_timestamp == AV_NOPTS_VALUE
                    ? fallback_timestamp_us : static_cast<uint64_t>(frame->best_effort_timestamp);
                // The publisher logs its own failures and size changes, once each.
                if (publisher.Publish(frame, timestamp_us) == GpuPublishResult::RingFull) {
                    ++telemetry.gpu_backpressure_drops;
                }
            } else {
                ++telemetry.software_frames;
                if (!telemetry.first_frame_reported) {
                    telemetry.first_frame_reported = true;
                    log_line(stderr, "ERROR: decoder returned %s, not a D3D11 surface\n",
                            av_get_pix_fmt_name(static_cast<AVPixelFormat>(frame->format)));
                }
            }
            av_frame_unref(frame);
            continue;
        }
        if (status == AVERROR(EAGAIN) || status == AVERROR_EOF) return 0;
        log_line(stderr, "ERROR: avcodec_receive_frame failed: %d\n", status);
        return status;
    }
}

struct SessionResult {
    uint64_t frames = 0;
    bool stalled = false;  // the link went silent instead of closing
};

// `failover`: another transport stands by, so a silent link ends the session
// quickly.
static SessionResult receive_session(SOCKET fd, ObsUdpRelay* relay, bool failover) {
    const bool obsUdpRelay = relay != nullptr;
    DecodeTelemetry decodeTelemetry{};
    GpuFramePublisher gpuPublisher{};
    AVCodecContext *dec = obsUdpRelay ? nullptr : init_decoder(decodeTelemetry);
    StreamTimingStats timing;
    timing.BeginSession();
    AVPacket *packet = av_packet_alloc();
    AVFrame *decodedFrame = av_frame_alloc();
    if (!packet || !decodedFrame) {
        log_line(stderr, "ERROR: FFmpeg packet/frame allocation failed\n");
        av_packet_free(&packet);
        av_frame_free(&decodedFrame);
        if (dec) avcodec_free_context(&dec);
        return {};
    }

    SessionResult result;
    std::vector<uint8_t> hdr(STREAM_HEADER_SIZE);
    uint64_t frames = 0, decoded = 0;
    uint64_t skippedUntilRandomAccess = 0, relayWriteFailures = 0, relayGateDrops = 0;
    uint64_t keepalives = 0;  // the phone had no frame but the link was alive
    bool waitingForRandomAccess = true;
    uint64_t previousTimestampUs = 0;
    SourceGapCounter sourceGapFrames;
    // STAT rates cover the frames since the previous STAT line, so a problem
    // in hour three of a long stream is not averaged away.
    auto windowStart = std::chrono::steady_clock::now();
    uint64_t windowStartFrame = 0, windowStartSourceUs = 0;
    log_line(stdout, "INFO: waiting for first HEVC frame from iPhone\n");

    while (true) {
        const long headerTimeoutMs = !failover ? kHeaderIdleTimeoutMs
            : frames == 0 ? kFailoverFirstFrameTimeoutMs : kFailoverStallTimeoutMs;
        if (!read_exact(fd, hdr.data(), STREAM_HEADER_SIZE, "stream header",
                        read_deadline_ms(headerTimeoutMs, headerTimeoutMs), &result.stalled)) break;
        stream_header_t h = {};
        if (!stream_header_read(hdr.data(), &h) || !stream_header_is_valid(&h)) {
            log_line(stderr, "ERROR: invalid stream header, stream desync\n");
            break;
        }
        const long payloadTimeoutMs = failover ? kFailoverStallTimeoutMs : kPayloadTimeoutMs;
        if (stream_header_is_keepalive(&h)) {
            // Not a frame: no packet, no relay, decoder, join gate or timing.
            // The reason byte is only for the phone's own logs today.
            uint8_t keepaliveReason = 0;
            if (!read_exact(fd, &keepaliveReason, STREAM_KEEPALIVE_SIZE, "keepalive",
                            read_deadline_ms(payloadTimeoutMs, payloadTimeoutMs), &result.stalled)) break;
            ++keepalives;
            continue;
        }
        if (h.codec != STREAM_CODEC_HEVC) {
            log_line(stderr, "ERROR: unsupported stream codec %u\n", static_cast<unsigned>(h.codec));
            break;
        }
        // av_new_packet supplies AV_INPUT_BUFFER_PADDING_SIZE zero bytes, which
        // optimized FFmpeg bitstream readers are allowed to read past payload.
        if (av_new_packet(packet, static_cast<int>(h.frame_size)) < 0) {
            log_line(stderr, "ERROR: av_new_packet failed for %u bytes\n", h.frame_size);
            break;
        }
        if (!read_exact(fd, packet->data, h.frame_size, "video frame",
                        read_deadline_ms(payloadTimeoutMs, kPayloadCapMs), &result.stalled)) {
            av_packet_unref(packet);
            break;
        }
        const uint64_t arrivalUs = static_cast<uint64_t>(
            std::chrono::duration_cast<std::chrono::microseconds>(
                std::chrono::steady_clock::now().time_since_epoch()).count());
        timing.OnFrame(h.timestamp_us, arrivalUs);
        packet->pts = static_cast<int64_t>(h.timestamp_us);
        packet->dts = packet->pts;
        const HevcAccessUnitInfo accessUnit = InspectHevcAccessUnit(packet->data, h.frame_size);

        if (waitingForRandomAccess) {
            if (!accessUnit.IsDecoderJoinPoint()) {
                ++skippedUntilRandomAccess;
                if (skippedUntilRandomAccess == 1 || skippedUntilRandomAccess % 60 == 0) {
                    log_line(stderr,
                            "INFO: waiting for HEVC VPS/SPS/PPS+IDR join AU; "
                            "skipped %llu frames\n",
                            static_cast<unsigned long long>(skippedUntilRandomAccess));
                }
                av_packet_unref(packet);
                continue;
            }
            if (dec) avcodec_flush_buffers(dec);
            waitingForRandomAccess = false;
            log_line(stdout, "INFO: HEVC decoder-join AU received after %llu skipped frames\n",
                   static_cast<unsigned long long>(skippedUntilRandomAccess));
        }

        if (frames == 0) {
            log_line(stdout, "INFO: first HEVC packet=%u bytes frame=%u\n",
                   h.frame_size, h.frame_number);
            windowStart = std::chrono::steady_clock::now();
            windowStartFrame = 1;
            windowStartSourceUs = h.timestamp_us;
        }
        // Learns the 60 or 30 fps cadence, so Cinematic frames are not gaps.
        sourceGapFrames.OnTimestamp(h.timestamp_us);
        previousTimestampUs = h.timestamp_us;

        frames++;

        if (obsUdpRelay) {
            const RelayWriteResult written = relay->Write(*packet, arrivalUs, accessUnit);
            if (written == RelayWriteResult::Failed) {
                ++relayWriteFailures;
            } else if (written == RelayWriteResult::GateDrop) {
                ++relayGateDrops;
            }
        }

        // Default mode decodes with FFmpeg/D3D11VA for the GPU frame publisher.
        if (dec) {
            int status = avcodec_send_packet(dec, packet);
            if (status == AVERROR(EAGAIN)) {
                if (drain_decoder(dec, decodedFrame, decoded, decodeTelemetry, gpuPublisher,
                                  h.timestamp_us) == 0) {
                    status = avcodec_send_packet(dec, packet);
                }
            }
            if (status < 0) {
                log_line(stderr, "ERROR: avcodec_send_packet failed: %d\n", status);
            } else {
                drain_decoder(dec, decodedFrame, decoded, decodeTelemetry, gpuPublisher,
                              h.timestamp_us);
            }
        }
        av_packet_unref(packet);

        if (frames % 120 == 0) {
            const auto now = std::chrono::steady_clock::now();
            const double windowSeconds = std::chrono::duration<double>(now - windowStart).count();
            const double windowIntervals = static_cast<double>(frames - windowStartFrame);
            const double recvFps = windowSeconds > 0 ? windowIntervals / windowSeconds : 0.0;
            const double sourceSeconds = previousTimestampUs > windowStartSourceUs
                ? static_cast<double>(previousTimestampUs - windowStartSourceUs) / 1'000'000.0 : 0.0;
            const double sourceFps = sourceSeconds > 0 ? windowIntervals / sourceSeconds : 0.0;
            log_line(stdout, "STAT: recv=%.1f fps sourcePTS=%.1f gaps=%llu relayDrop=%llu relayGateDrop=%llu decode=%llu gpu=%llu cpu=%llu ringDrop=%llu "
                   "extraDelayMs=%.1f maxExtraMs=%.1f maxGapMs=%.1f burst=%u skewMs=%.1f keepalive=%llu mode=%s frames\n",
                   recvFps, sourceFps,
                   static_cast<unsigned long long>(sourceGapFrames.GapFrames()),
                   static_cast<unsigned long long>(relayWriteFailures),
                   static_cast<unsigned long long>(relayGateDrops),
                   static_cast<unsigned long long>(decoded),
                   static_cast<unsigned long long>(decodeTelemetry.d3d11_frames),
                   static_cast<unsigned long long>(decodeTelemetry.software_frames),
                   static_cast<unsigned long long>(decodeTelemetry.gpu_backpressure_drops),
                   timing.ExtraDelayUs() / 1000.0,
                   timing.WindowMaxExtraDelayUs() / 1000.0,
                   timing.MaxArrivalGapUs() / 1000.0,
                   static_cast<unsigned>(timing.BurstFrames()),
                   timing.SkewUs() / 1000.0,
                   static_cast<unsigned long long>(keepalives),
                   obsUdpRelay ? (relay->IsTcp() ? "OBS_TCP_HEVC" : "OBS_UDP_HEVC") : "GPU_RING");
            timing.ResetWindow();
            windowStart = now;
            windowStartFrame = frames;
            windowStartSourceUs = previousTimestampUs;
        }
    }

    av_packet_free(&packet);
    av_frame_free(&decodedFrame);
    if (dec) avcodec_free_context(&dec);
    log_line(stdout, "INFO: done, received %llu frames\n",
           static_cast<unsigned long long>(frames));
    result.frames = frames;
    return result;
}

// Find the phone on the LAN through Bonjour (_ipcamstream._tcp) with the
// Windows DNS-SD API. Everything announced on the LAN is untrusted: the pure
// validators in wifi_discovery.h decide what we will connect to.
namespace {
struct WifiDiscoveryState {
    std::mutex mutex;
    uintptr_t generation = 0;  // callbacks from an older attempt are ignored
    std::string instance;      // validated service instance name
    std::string host;          // validated dotted IPv4 address
    HANDLE event = nullptr;    // signalled when the current step has a result
};
WifiDiscoveryState g_wifi;

// ASCII-only narrowing: anything else is rejected by the validator.
std::string narrow_ascii(const wchar_t* wide) {
    std::string out;
    if (wide == nullptr) return out;
    for (; *wide != L'\0' && out.size() <= wifi_discovery::kMaxNameBytes; ++wide) {
        out.push_back(*wide < 0x80 ? static_cast<char>(*wide) : '\x7F');
    }
    return out;
}

VOID WINAPI on_wifi_browse(DWORD status, PVOID context, PDNS_RECORD records) {
    if (records == nullptr) return;
    if (status == ERROR_SUCCESS) {
        std::lock_guard<std::mutex> lock(g_wifi.mutex);
        if (reinterpret_cast<uintptr_t>(context) == g_wifi.generation && g_wifi.instance.empty()) {
            for (auto* record = reinterpret_cast<PDNS_RECORDW>(records); record != nullptr;
                 record = record->pNext) {
                // TTL 0 is a goodbye: the service went away.
                if (record->wType != DNS_TYPE_PTR || record->dwTtl == 0) continue;
                const std::string name = narrow_ascii(record->Data.PTR.pNameHost);
                if (!wifi_discovery::IsServiceInstanceName(name)) continue;
                g_wifi.instance = name;
                SetEvent(g_wifi.event);
                break;
            }
        }
    }
    DnsRecordListFree(records, DnsFreeRecordList);
}

VOID WINAPI on_wifi_resolve(DWORD status, PVOID context, PDNS_SERVICE_INSTANCE instance) {
    if (instance == nullptr) return;
    if (status == ERROR_SUCCESS && instance->ip4Address != nullptr) {
        uint8_t octets[4];
        std::memcpy(octets, instance->ip4Address, sizeof(octets));  // network order
        const auto host = wifi_discovery::FormatEndpoint(octets, instance->wPort, DEVICE_PORT);
        std::lock_guard<std::mutex> lock(g_wifi.mutex);
        if (reinterpret_cast<uintptr_t>(context) == g_wifi.generation && host) {
            g_wifi.host = *host;
            SetEvent(g_wifi.event);
        }
    }
    DnsServiceFreeInstance(instance);
}

// Waits in short slices so a stop request is noticed quickly.
bool wait_wifi_step(int timeoutMs) {
    for (int waited = 0; waited < timeoutMs && !g_stopRequested.load(); waited += 100) {
        if (WaitForSingleObject(g_wifi.event, 100) == WAIT_OBJECT_0) return true;
    }
    return false;
}
}  // namespace

// Returns the phone's IPv4 address, or an empty string when none was found.
// Never fatal: the caller retries on the next connection attempt. One lookup at
// a time (g_wifi): --wifi runs it here, the default mode only on the standby thread.
static std::string discover_iphone_wifi_host() {
    static std::mutex discoveryMutex;
    std::lock_guard<std::mutex> oneLookup(discoveryMutex);
    constexpr int kStepTimeoutMs = 3000;
    if (g_wifi.event == nullptr) g_wifi.event = CreateEventW(nullptr, TRUE, FALSE, nullptr);
    if (g_wifi.event == nullptr) return std::string();

    uintptr_t generation;
    {
        std::lock_guard<std::mutex> lock(g_wifi.mutex);
        generation = ++g_wifi.generation;
        g_wifi.instance.clear();
        g_wifi.host.clear();
        ResetEvent(g_wifi.event);
    }
    DNS_SERVICE_CANCEL browseCancel{};
    DNS_SERVICE_BROWSE_REQUEST browse{};
    browse.Version = DNS_QUERY_REQUEST_VERSION1;
    browse.QueryName = L"_ipcamstream._tcp.local";
    browse.pBrowseCallback = on_wifi_browse;
    browse.pQueryContext = reinterpret_cast<PVOID>(generation);
    if (DnsServiceBrowse(&browse, &browseCancel) != DNS_REQUEST_PENDING) {
        log_line(stderr, "WARN: Wi-Fi discovery could not start\n");
        return std::string();
    }
    const bool browsed = wait_wifi_step(kStepTimeoutMs);
    DnsServiceBrowseCancel(&browseCancel);
    std::string instance;
    {
        std::lock_guard<std::mutex> lock(g_wifi.mutex);
        instance = g_wifi.instance;
        generation = ++g_wifi.generation;  // late browse callbacks are now ignored
        ResetEvent(g_wifi.event);
    }
    if (!browsed || instance.empty()) return std::string();

    std::wstring query(instance.begin(), instance.end());
    DNS_SERVICE_CANCEL resolveCancel{};
    DNS_SERVICE_RESOLVE_REQUEST resolve{};
    resolve.Version = DNS_QUERY_REQUEST_VERSION1;
    resolve.QueryName = query.data();
    resolve.pResolveCompletionCallback = on_wifi_resolve;
    resolve.pQueryContext = reinterpret_cast<PVOID>(generation);
    if (DnsServiceResolve(&resolve, &resolveCancel) != DNS_REQUEST_PENDING) {
        log_line(stderr, "WARN: Wi-Fi discovery could not resolve %s\n", instance.c_str());
        return std::string();
    }
    const bool resolved = wait_wifi_step(kStepTimeoutMs);
    DnsServiceResolveCancel(&resolveCancel);
    std::string host;
    {
        std::lock_guard<std::mutex> lock(g_wifi.mutex);
        host = g_wifi.host;
        ++g_wifi.generation;
    }
    if (!resolved || host.empty()) {
        log_line(stderr, "WARN: Wi-Fi discovery: %s did not resolve to a usable IPv4 address\n", instance.c_str());
        return std::string();
    }
    return host;
}

// Default mode: while the phone streams over USB, keep its Wi-Fi address known,
// so a USB failure switches at once instead of first searching the network, and
// say before it matters when there is no standby. Lookups only: nothing connects
// until USB has failed.
class WifiStandby final {
public:
    WifiStandby() : thread_([this] { Run(); }) {}
    ~WifiStandby() {
        stop_.store(true);
        thread_.join();
    }
    WifiStandby(const WifiStandby&) = delete;
    WifiStandby& operator=(const WifiStandby&) = delete;

    std::string Host() {
        std::lock_guard<std::mutex> lock(mutex_);
        return host_;
    }
    void SetPaused(bool paused) { paused_.store(paused); }
    // The address is missing or did not answer: look the phone up again now
    // instead of at the next refresh. Never waits for the lookup.
    void RefreshNow() { refreshNow_.store(true); }

private:
    // One mDNS query, no connect (LS-11): a new DHCP address is known within
    // 10 s, not 30 s, so a failover rarely starts with a dead address.
    static constexpr int kRefreshMs = 10'000;
    static constexpr int kMissesBeforeWarning = 2;  // one lost mDNS reply is normal

    void SetHost(const std::string& host) {
        std::lock_guard<std::mutex> lock(mutex_);
        host_ = host;
    }

    bool Stopping() const { return stop_.load() || g_stopRequested.load(); }

    void Run() {
        std::string announced;
        int misses = 0;
        while (!Stopping()) {
            if (!paused_.load()) {
                const std::string host = discover_iphone_wifi_host();
                if (Stopping()) return;
                if (host.empty()) {
                    // Keep the last address: the phone may just have missed one query.
                    if (++misses == kMissesBeforeWarning) {
                        announced.clear();
                        SetHost(std::string());
                        log_line(stderr, "WARN: Wi-Fi standby: no iPhone on Wi-Fi; turn on the Wi-Fi switch in the app "
                                         "or a USB failure stops the video\n");
                    }
                } else {
                    misses = 0;
                    SetHost(host);
                    if (host != announced) {
                        announced = host;
                        log_line(stdout, "INFO: Wi-Fi standby ready at %s\n", host.c_str());
                    }
                }
            }
            for (int waited = 0; waited < kRefreshMs && !Stopping() && !refreshNow_.exchange(false); waited += 50) {
                std::this_thread::sleep_for(std::chrono::milliseconds(50));
            }
        }
    }

    std::mutex mutex_;
    std::string host_;  // guarded by mutex_
    std::atomic<bool> stop_{false};
    std::atomic<bool> paused_{false};
    std::atomic<bool> refreshNow_{false};
    std::thread thread_;  // last: it uses the members above
};

static constexpr int kReconnectDelayMs = 250;    // after a session ends
static constexpr int kNoDeviceRetryMs = 1'000;   // while no phone answers

// Sleeps in 50 ms slices so a stop request is not delayed.
static void sleep_unless_stopped(int totalMs) {
    for (int waited = 0; waited < totalMs && !g_stopRequested.load(); waited += 50) {
        std::this_thread::sleep_for(std::chrono::milliseconds(50));
    }
}

// After a session starts, ask the phone for a pending crash report once.
// The phone listens on a separate port only while it holds an undelivered
// report, so normally this is one refused connection. It runs on its own short
// thread with bounded timeouts and never touches the video path.
static std::atomic<bool> g_crashFetchBusy{false};

static SOCKET connect_crash_port(const std::string& host, bool directTcp) {
    const unsigned port = crash_report::kPort;
    if (directTcp) {
        return host.empty() ? INVALID_SOCKET : connect_tcp(host.c_str(), false, port);
    }
    // Same device choice as connect_to_device: IPHONE_CAMERA_UDID, else the
    // first USB device, so the report comes from the phone that streams.
    const char* wantedUdid = std::getenv("IPHONE_CAMERA_UDID");
    if (wantedUdid && *wantedUdid == '\0') wantedUdid = nullptr;
    usbmuxd_device_info_t* list = nullptr;
    const int count = usbmuxd_get_device_list(&list);
    int handle = -1;
    for (int index = 0; index < count; ++index) {
        if (list[index].conn_type != CONNECTION_TYPE_USB) continue;
        if (wantedUdid && std::strcmp(list[index].udid, wantedUdid) != 0) continue;
        handle = static_cast<int>(list[index].handle);
        break;
    }
    if (list != nullptr) usbmuxd_device_list_free(&list);
    if (handle >= 0) {
        const int fd = usbmuxd_connect(handle, port);
        if (fd >= 0) return static_cast<SOCKET>(fd);
    }
    return connect_tcp(host.c_str(), true, port);  // Personal Hotspot fallback
}

// Wide (UTF-16) paths throughout: the ANSI APIs turn a non-ASCII folder name
// (for example a user name outside the ANSI code page) into '?' and fail.
static std::wstring crash_report_directory() {
    std::vector<wchar_t> path(MAX_PATH);
    DWORD length = 0;
    // Long-path aware: grow the buffer while the module path is truncated.
    for (int attempt = 0; attempt < 4; ++attempt) {
        length = GetModuleFileNameW(nullptr, path.data(), static_cast<DWORD>(path.size()));
        if (length < path.size()) break;
        path.resize(path.size() * 2);
        length = 0;
    }
    std::wstring directory(path.data(), length);
    const size_t slash = directory.find_last_of(L"\\/");
    directory = slash == std::wstring::npos ? std::wstring(L".") : directory.substr(0, slash);
    return directory + L"\\crash-reports";
}

// The file name is ASCII by construction (crash_report::FileName).
static std::wstring widen_ascii(const std::string& text) {
    return std::wstring(text.begin(), text.end());
}

// UTF-8 for the log line; a failed conversion logs an empty path, not garbage.
static std::string utf8_path(const std::wstring& path) {
    const int bytes = WideCharToMultiByte(CP_UTF8, 0, path.c_str(), static_cast<int>(path.size()),
                                          nullptr, 0, nullptr, nullptr);
    if (bytes <= 0) return std::string();
    std::string out(static_cast<size_t>(bytes), '\0');
    WideCharToMultiByte(CP_UTF8, 0, path.c_str(), static_cast<int>(path.size()),
                        out.data(), bytes, nullptr, nullptr);
    return out;
}

static void fetch_crash_report(std::string host, bool directTcp) {
    const SOCKET fd = connect_crash_port(host, directTcp);
    if (fd != INVALID_SOCKET) {
        uint8_t header[crash_report::kHeaderSize];
        const bool gotHeader = read_exact(fd, header, sizeof(header), "crash report header",
                                          read_deadline_ms(5'000, 5'000));
        const auto length = gotHeader ? crash_report::ParseHeader(header) : std::nullopt;
        if (gotHeader && !length) {
            log_line(stderr, "WARN: ignoring an invalid crash report header from the phone\n");
        } else if (length) {
            std::vector<uint8_t> payload(*length);
            if (read_exact(fd, payload.data(), payload.size(), "crash report", read_deadline_ms(10'000, 10'000))) {
                const std::wstring directory = crash_report_directory();
                CreateDirectoryW(directory.c_str(), nullptr);  // fine if it already exists
                SYSTEMTIME now{};
                GetLocalTime(&now);
                const std::wstring widePath = directory + L"\\" + widen_ascii(
                    crash_report::FileName(now.wYear, now.wMonth, now.wDay, now.wHour, now.wMinute, now.wSecond));
                const std::string path = utf8_path(widePath);
                FILE* file = _wfopen(widePath.c_str(), L"wb");
                const bool saved = file != nullptr &&
                    std::fwrite(payload.data(), 1, payload.size(), file) == payload.size();
                if (file != nullptr) std::fclose(file);
                if (saved) {
                    const char ack = static_cast<char>(crash_report::kAck);
                    send(fd, &ack, 1, 0);  // only now may the phone delete its copy
                    log_line(stdout, "INFO: iPhone crash report saved to %s (%zu bytes)\n", path.c_str(), payload.size());
                } else {
                    log_line(stderr, "WARN: could not save the iPhone crash report to %s\n", path.c_str());
                }
            }
        }
        closesocket(fd);
    }
    g_crashFetchBusy.store(false);
}

static void start_crash_report_fetch(const std::string& host, bool directTcp) {
    bool expected = false;
    if (!g_crashFetchBusy.compare_exchange_strong(expected, true)) return;
    std::thread(fetch_crash_report, host, directTcp).detach();
}

static int run_receiver(bool obsUdpRelay, bool obsTcp, const std::string& usbNetworkHost,
                        bool directTcp, bool wifiDiscover, bool autoWifiFallback, bool obsDecoderCap) {
    // Keep one MPEG-TS muxer alive across phone reconnects. This preserves its
    // transport-stream continuity counters and the OBS-facing timestamp domain.
    // This helper also guarantees the relay closes while Winsock is still live.
    ObsUdpRelay relay;
    if (obsUdpRelay && obsTcp) relay.UseTcp();
    if (!obsDecoderCap) relay.DisableObsDecoderCap();
    if (obsUdpRelay && !relay.Open(false)) {
        // Never exit on an OBS-side failure: keep receiving and
        // reopen the relay on the first decoder-join AU.
        log_line(stderr, "WARN: OBS relay could not open; retrying on the next HEVC keyframe\n");
        relay.ArmRecovery();
    }

    const auto nowMs = [] {
        return static_cast<int64_t>(std::chrono::duration_cast<std::chrono::milliseconds>(
            std::chrono::steady_clock::now().time_since_epoch()).count());
    };
    transport_failover::Policy failover;
    std::optional<WifiStandby> standby;
    if (autoWifiFallback) standby.emplace();
    // LS-11: a standby address that did not answer. When the lookup it triggers
    // returns a different address, Wi-Fi gets one extra try at once.
    std::string staleStandbyHost;
    while (!g_stopRequested.load()) {
        // Wi-Fi mode looks the phone up on every attempt: a DHCP lease may have
        // moved it. No result is a normal retry, never an exit.
        // Default mode: transport_failover.h decides, USB first. The phone
        // announces itself on Wi-Fi only while its Wi-Fi switch is on.
        const std::string standbyHost = standby ? standby->Host() : std::string();
        const bool retryFreshStandby = !staleStandbyHost.empty() && !standbyHost.empty() && standbyHost != staleStandbyHost;
        if (retryFreshStandby) staleStandbyHost.clear();  // one extra try, never more
        const transport_failover::Transport transport = retryFreshStandby
            ? transport_failover::Transport::WiFi
            : failover.Next(nowMs(), standby && !standby->Host().empty());
        const bool wifiAttempt = wifiDiscover ||
            (autoWifiFallback && transport == transport_failover::Transport::WiFi);
        std::string target = usbNetworkHost;
        const bool overNetwork = directTcp || wifiAttempt;
        SOCKET fd = INVALID_SOCKET;
        if (wifiAttempt && standby) {
            // Only the known address: a search takes seconds in which USB could
            // be back, so it runs on the standby thread while this loop goes on.
            target = standbyHost;
            if (!target.empty()) {
                log_line(stdout, "INFO: auto-switching to Wi-Fi %s\n", target.c_str());
                fd = connect_to_device(target.c_str(), true);
            }
            if (fd == INVALID_SOCKET) standby->RefreshNow();
            if (fd == INVALID_SOCKET && !retryFreshStandby && !target.empty()) staleStandbyHost = target;
        } else {
            if (wifiAttempt) {
                target = discover_iphone_wifi_host();
                if (!target.empty()) {
                    log_line(stdout, "INFO: Wi-Fi discovery found the iPhone at %s\n", target.c_str());
                } else if (!g_stopRequested.load()) {
                    log_line(stderr, "INFO: no iPhone found on Wi-Fi (is Wi-Fi mode on in the app?)\n");
                }
            }
            fd = connect_to_device(target.c_str(), overNetwork);
        }
        if (fd != INVALID_SOCKET) {
            staleStandbyHost.clear();
            // Keep Windows from sleeping while a phone streams: OBS blocks
            // sleep only while it records or streams, not while it previews.
            // The display may still turn off.
            SetThreadExecutionState(ES_CONTINUOUS | ES_SYSTEM_REQUIRED);
            start_crash_report_fetch(target, overNetwork);
            if (standby) standby->SetPaused(wifiAttempt);
            const SessionResult session = receive_session(fd, obsUdpRelay ? &relay : nullptr, autoWifiFallback);
            if (standby) standby->SetPaused(false);
            failover.OnSessionEnded(transport, nowMs(), session.frames, session.stalled);
            relay.ReleaseObsDecoderCap();
            SetThreadExecutionState(ES_CONTINUOUS);
            closesocket(fd);
            if (g_stopRequested.load()) break;
            // The phone is usually still there (app relaunch, preset change,
            // a timed-out frame): reconnect quickly so OBS freezes briefly.
            log_line(stderr, "WARN: stream ended; reconnecting in 250 ms\n");
            sleep_unless_stopped(kReconnectDelayMs);
        } else if (autoWifiFallback && !failover.OnAttemptFailed(transport)) {
            // One transport failed: try the other right away.
        } else {
            log_line(stderr, "INFO: retrying iPhone connection in 1 second\n");
            sleep_unless_stopped(kNoDeviceRetryMs);
        }
    }
    log_line(stdout, "INFO: stop requested; closing OBS relay\n");
    return 0;
}

// Ctrl+C, Ctrl+Break and closing the console window all request a clean stop.
// The relay then writes its MPEG-TS trailer and closes before WSACleanup.
// The handler runs on its own thread.
static BOOL WINAPI console_control_handler(DWORD event) {
    switch (event) {
        case CTRL_C_EVENT:
        case CTRL_BREAK_EVENT:
            g_stopRequested.store(true);
            return TRUE;
        case CTRL_CLOSE_EVENT:
            g_stopRequested.store(true);
            // Windows terminates the process as soon as this handler returns
            // (and after about 5 s regardless). Wait for main to finish the
            // clean shutdown; every wait in the receiver is sliced at <= 250 ms.
            if (g_stoppedEvent) WaitForSingleObject(g_stoppedEvent, kCloseWaitMs);
            return TRUE;
        default:
            return FALSE;
    }
}

// Clicking the console enables QuickEdit selection, which suspends any thread
// that writes to the console. The relay must never stall on a log line.
static void disable_console_quick_edit() {
    HANDLE input = GetStdHandle(STD_INPUT_HANDLE);
    DWORD mode = 0;
    if (input == nullptr || input == INVALID_HANDLE_VALUE || !GetConsoleMode(input, &mode)) return;
    mode &= ~static_cast<DWORD>(ENABLE_QUICK_EDIT_MODE);
    mode |= ENABLE_EXTENDED_FLAGS;
    SetConsoleMode(input, mode);
}

int main(int argc, char** argv) {
    // Our lines bypass the CRT buffers (log_line). Redirected to a file, stdout
    // would otherwise be fully buffered, so keep any library output on it
    // unbuffered too: in order with stderr, and not lost if the process dies.
    setvbuf(stdout, nullptr, _IONBF, 0);
    // One receiver per PC. A second one would fight the first for the phone's
    // port and the OBS relay port, and each would keep dropping the other's
    // session. The handle stays open for the process lifetime; Windows releases
    // the mutex when the process exits, however it exits.
    // A receiver started as administrator owns a mutex this process may not
    // open: that is NULL with ERROR_ACCESS_DENIED, and also means "running".
    HANDLE singleInstance =
        CreateMutexW(nullptr, FALSE, L"Local\\IPhoneCameraStream.Receiver");
    const DWORD mutexError = GetLastError();
    if ((singleInstance != nullptr && mutexError == ERROR_ALREADY_EXISTS) ||
        (singleInstance == nullptr && mutexError == ERROR_ACCESS_DENIED)) {
        log_line(stderr, "ERROR: another receiver.exe is already running; close it first\n");
        if (singleInstance != nullptr) CloseHandle(singleInstance);
        return 2;
    }
    if (singleInstance == nullptr) {
        log_line(stderr, "WARN: cannot check for another receiver.exe (error %lu)\n",
                 static_cast<unsigned long>(mutexError));
    }
    WSADATA winsock{};
    if (WSAStartup(MAKEWORD(2, 2), &winsock) != 0) {
        log_line(stderr, "ERROR: WSAStartup failed\n");
        return 1;
    }
    disable_console_quick_edit();
    g_stoppedEvent = CreateEventW(nullptr, TRUE, FALSE, nullptr);
    SetConsoleCtrlHandler(console_control_handler, TRUE);

    // Keep running across app restarts, lock/unlock recovery, and USB reconnects.
    // A double-clicked receiver must wait for the iPhone instead of flashing away.
    const char* environmentHost = std::getenv("IPHONE_CAMERA_HOST");
    // OBS relay is the production path.  Make it the double-click/default
    // behavior so users do not have to remember a command-line switch.
    bool obsUdpRelay = true;
    bool obsTcp = false;  // opt-in until validated on the device
    const char* explicitHost = nullptr;
    const char* directHost = nullptr;
    bool wifiDiscover = false;
    bool usbOnly = false;
    bool obsDecoderCap = true;
    for (int index = 1; index < argc; ++index) {
        if (std::strcmp(argv[index], "--obs-udp") == 0) {
            obsUdpRelay = true;
            obsTcp = false;
        } else if (std::strcmp(argv[index], "--obs-tcp") == 0) {
            obsUdpRelay = true;
            obsTcp = true;
        } else if (std::strcmp(argv[index], "--gpu-ring") == 0) {
            // Retain the old diagnostic publisher only for development.
            obsUdpRelay = false;
        } else if (std::strcmp(argv[index], "--wifi") == 0) {
            wifiDiscover = true;
        } else if (std::strcmp(argv[index], "--usb-only") == 0) {
            usbOnly = true;
        } else if (std::strcmp(argv[index], "--no-obs-thread-cap") == 0) {
            obsDecoderCap = false;
        } else if (std::strcmp(argv[index], "--host") == 0) {
            if (index + 1 >= argc) {
                log_line(stderr, "Usage: receiver.exe [--obs-udp|--obs-tcp|--gpu-ring] [--wifi | --host <iPhone address> | --usb-only] [--no-obs-thread-cap] [iPhone USB host]\n");
                return 2;
            }
            directHost = argv[++index];
        } else if (!explicitHost) {
            explicitHost = argv[index];
        } else {
            log_line(stderr, "Usage: receiver.exe [--obs-udp|--obs-tcp|--gpu-ring] [--wifi | --host <iPhone address> | --usb-only] [--no-obs-thread-cap] [iPhone USB host]\n");
            return 2;
        }
    }
    // An explicit --host wins over discovery. A positional USB host is a USB
    // setting and makes no sense together with Wi-Fi discovery.
    if (directHost != nullptr) wifiDiscover = false;
    if (wifiDiscover && explicitHost != nullptr) {
        log_line(stderr, "ERROR: --wifi cannot be combined with a USB host argument\n");
        return 2;
    }
    const bool directTcp = directHost != nullptr;
    // No transport flag: USB first, Wi-Fi discovery as the fallback.
    const bool autoWifiFallback = !directTcp && !wifiDiscover && !usbOnly;
    const std::string discoveredHost = (directTcp || wifiDiscover) ? std::string() : discover_iphone_usb_host();
    const std::string usbNetworkHost = directTcp ? directHost : explicitHost ? explicitHost :
        (environmentHost && *environmentHost ? environmentHost :
         (discoveredHost.empty() ? kPersonalHotspotGateway : discoveredHost));
    log_line(stdout, "INFO: iPhone Camera USB receiver build=%s\n",
           !obsUdpRelay ? "GPU_RING_DIAGNOSTICS_V2" : obsTcp ? "OBS_TCP_HEVC_RELAY_V1" : "OBS_UDP_HEVC_RELAY_V1");
    if (wifiDiscover) {
        log_line(stdout, "INFO: iPhone Camera receiver started; Wi-Fi discovery (_ipcamstream._tcp) port=%u\n",
               DEVICE_PORT);
    } else if (directTcp) {
        log_line(stdout, "INFO: iPhone Camera receiver started; direct TCP host=%s port=%u\n",
               usbNetworkHost.c_str(), DEVICE_PORT);
    } else {
        log_line(stdout, "INFO: iPhone Camera USB receiver started; USB-network host=%s port=%u%s\n",
               usbNetworkHost.c_str(), DEVICE_PORT,
               autoWifiFallback ? "; Wi-Fi fallback when no USB iPhone" : "");
    }
    const int receiverStatus = run_receiver(obsUdpRelay, obsTcp, usbNetworkHost, directTcp, wifiDiscover, autoWifiFallback,
                                              obsDecoderCap);
    WSACleanup();
    if (g_wifi.event) CloseHandle(g_wifi.event);
    // Let a waiting close-window handler return now that shutdown is complete.
    // The handle stays open: the handler thread may still be waiting on it.
    if (g_stoppedEvent) SetEvent(g_stoppedEvent);
    return receiverStatus;
}
