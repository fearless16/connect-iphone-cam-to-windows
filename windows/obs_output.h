// The receiver's OBS output: the loopback MPEG-TS relay (UDP, or TCP with
// --obs-tcp) and the OBS decoder thread cap. Header-only, included once by
// receiver.cpp, so the receiver build lines stay the same.
#pragma once

#include <winsock2.h>
#include <ws2tcpip.h>
#include <iphlpapi.h>
#include <windows.h>

#include <algorithm>
#include <chrono>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <cwchar>
#include <string>
#include <vector>

#include "hevc_access_unit.h"
#include "hevc_sps.h"
#include "obs_decoder_cap.h"
#include "obs_tcp_flow.h"
#include "receiver_log.h"
#include "relay_recovery.h"
#include "relay_timestamp.h"

extern "C" {
#include <libavcodec/avcodec.h>
#include <libavformat/avformat.h>
#include <libavutil/error.h>
#include <libavutil/avutil.h>
#include <libavutil/dict.h>
}

// Outcome of one relay write. Gate drops are intentional (waiting for a
// decoder-join AU after a failure) and are counted apart from real failures.
enum class RelayWriteResult { Written, GateDrop, Failed };

// Finds the process on the other end of an accepted loopback connection: the
// TCP table row whose local end is the peer's address and port. Returns 0 when
// it is not found.
inline DWORD loopback_peer_process_id(SOCKET accepted, u_short listenPort) {
    sockaddr_in peer{};
    int peerSize = sizeof(peer);
    if (getpeername(accepted, reinterpret_cast<sockaddr*>(&peer), &peerSize) != 0 ||
        peer.sin_family != AF_INET) {
        return 0;
    }
    std::vector<uint8_t> storage;
    ULONG size = 0;
    for (int attempt = 0; attempt < 3; ++attempt) {
        const DWORD status = GetExtendedTcpTable(storage.empty() ? nullptr : storage.data(), &size, FALSE,
                                                 AF_INET, TCP_TABLE_OWNER_PID_CONNECTIONS, 0);
        if (status == ERROR_INSUFFICIENT_BUFFER) {
            storage.resize(size + 16 * sizeof(MIB_TCPROW_OWNER_PID));
            size = static_cast<ULONG>(storage.size());
            continue;
        }
        if (status != NO_ERROR || storage.empty()) return 0;
        const auto* table = reinterpret_cast<const MIB_TCPTABLE_OWNER_PID*>(storage.data());
        for (DWORD row = 0; row < table->dwNumEntries; ++row) {
            const MIB_TCPROW_OWNER_PID& entry = table->table[row];
            // Ports sit in network byte order in the low 16 bits.
            if (entry.dwLocalAddr == peer.sin_addr.s_addr &&
                static_cast<u_short>(entry.dwLocalPort) == peer.sin_port &&
                static_cast<u_short>(entry.dwRemotePort) == htons(listenPort)) {
                return entry.dwOwningPid;
            }
        }
        return 0;
    }
    return 0;
}

// Only OBS gets the decoder thread cap: other clients (ffplay, VLC) are left alone.
inline bool is_obs_process(HANDLE process) {
    wchar_t path[MAX_PATH]{};
    DWORD length = MAX_PATH;
    if (!QueryFullProcessImageNameW(process, 0, path, &length)) return false;
    const wchar_t* name = std::wcsrchr(path, L'\\');
    name = name ? name + 1 : path;
    return _wcsicmp(name, L"obs64.exe") == 0;
}

// Narrows OBS's CPU affinity while its Media Source opens the decoder, then
// restores it; obs_decoder_cap.h says why. Restores only the mask it set, so a
// change made meanwhile (Task Manager) stays. Every failure leaves OBS as it
// was; streaming never depends on this.
class ObsDecoderThreadCapper final {
public:
    ObsDecoderThreadCapper() = default;
    ObsDecoderThreadCapper(const ObsDecoderThreadCapper&) = delete;  // owns a process handle
    ObsDecoderThreadCapper& operator=(const ObsDecoderThreadCapper&) = delete;
    ~ObsDecoderThreadCapper() { Restore(); }

    void Disable() {
        Restore();
        enabled_ = false;
    }

    // A client connected to the relay socket listening on `listenPort`.
    void OnClientAccepted(SOCKET accepted, u_short listenPort) {
        Restore();
        if (!enabled_) return;
        const DWORD pid = loopback_peer_process_id(accepted, listenPort);
        if (pid == 0) return;
        HANDLE process = OpenProcess(PROCESS_QUERY_LIMITED_INFORMATION | PROCESS_SET_INFORMATION, FALSE, pid);
        if (!process) return;
        if (!is_obs_process(process)) {
            CloseHandle(process);
            return;
        }
        process_ = process;
        pid_ = pid;
        cap_.Arm();
    }

    // Bytes reached the client. One branch unless a cap is pending.
    void OnBytesSent() {
        if (!cap_.Active()) return;
        const uint64_t nowUs = static_cast<uint64_t>(std::chrono::duration_cast<std::chrono::microseconds>(
            std::chrono::steady_clock::now().time_since_epoch()).count());
        if (cap_.OnFrameSent(nowUs)) {
            Narrow();
        } else if (cap_.RestoreDue(nowUs)) {
            Restore();
        }
    }

    // Called for every phone frame, sent or not: restores OBS on time even
    // when OBS stops reading during the hold and no bytes reach it.
    void OnTick() {
        if (!cap_.Holding()) return;
        const uint64_t nowUs = static_cast<uint64_t>(std::chrono::duration_cast<std::chrono::microseconds>(
            std::chrono::steady_clock::now().time_since_epoch()).count());
        if (cap_.RestoreDue(nowUs)) Restore();
    }

    // The client left, a new one came, the phone session ended, or the receiver
    // exits: give OBS its CPUs back now.
    void Restore() {
        if (cap_.Holding() && process_) {
            DWORD_PTR current = 0;
            DWORD_PTR system = 0;
            if (!GetProcessAffinityMask(process_, &current, &system) || current != narrowed_) {
                log_line(stdout, "INFO: OBS CPU affinity changed meanwhile; left as it is\n");
            } else if (SetProcessAffinityMask(process_, original_)) {
                log_line(stdout, "INFO: OBS decoder thread cap released; OBS (pid %lu) has all its CPUs again\n",
                         static_cast<unsigned long>(pid_));
            } else {
                log_line(stderr, "WARN: could not restore OBS CPU affinity (error %lu)\n",
                         static_cast<unsigned long>(GetLastError()));
            }
        }
        Drop();
    }

private:
    void Narrow() {
        DWORD_PTR processMask = 0;
        DWORD_PTR systemMask = 0;
        if (!GetProcessAffinityMask(process_, &processMask, &systemMask)) {
            Drop();
            return;
        }
        const DWORD_PTR narrowed = static_cast<DWORD_PTR>(
            NarrowAffinityMask(processMask, ObsDecoderThreadCap::kCpus));
        if (narrowed == processMask) {
            Drop();  // already on few enough CPUs
            return;
        }
        if (!SetProcessAffinityMask(process_, narrowed)) {
            log_line(stderr, "WARN: could not narrow OBS CPU affinity (error %lu); OBS decodes with its default threads\n",
                     static_cast<unsigned long>(GetLastError()));
            Drop();
            return;
        }
        original_ = processMask;
        narrowed_ = narrowed;
        log_line(stdout, "INFO: OBS decoder thread cap: OBS (pid %lu) on %u CPUs while its decoder opens, "
                         "for %llu s\n",
                 static_cast<unsigned long>(pid_), ObsDecoderThreadCap::kCpus,
                 static_cast<unsigned long long>(ObsDecoderThreadCap::kHoldUs / 1'000'000));
    }

    void Drop() {
        cap_.Release();
        if (process_) CloseHandle(process_);
        process_ = nullptr;
        pid_ = 0;
        original_ = 0;
        narrowed_ = 0;
    }

    bool enabled_ = true;
    ObsDecoderThreadCap cap_{};
    HANDLE process_ = nullptr;
    DWORD pid_ = 0;
    DWORD_PTR original_ = 0;
    DWORD_PTR narrowed_ = 0;
};

// The loopback TCP endpoint OBS connects to (--obs-tcp, Media Source
// input tcp://127.0.0.1:12346). It binds 127.0.0.1 only, serves one
// client (a new connection replaces the old one: that is OBS reconnecting), and
// never blocks the receive loop.
class ObsTcpEndpoint final {
public:
    static constexpr u_short kPort = 12346;
    // Small on purpose: whatever sits in socket buffers when OBS stops reading
    // reaches OBS late. While OBS reads, a 1.5 MB keyframe still passes in
    // about 2 ms on loopback (e2e tcp_steady).
    static constexpr int kSendBufferBytes = 64 * 1024;

    ObsTcpEndpoint() = default;
    ObsTcpEndpoint(const ObsTcpEndpoint&) = delete;  // owns sockets
    ObsTcpEndpoint& operator=(const ObsTcpEndpoint&) = delete;
    ~ObsTcpEndpoint() {
        Disconnect();
        if (listener_ != INVALID_SOCKET) closesocket(listener_);
    }

    // Accepts a waiting OBS connection and notices a closed one. Returns true
    // when the attached client changed (connected, replaced, or gone).
    bool Poll() {
        decoder_cap_.OnTick();
        if (listener_ == INVALID_SOCKET && !Listen()) return false;
        fd_set readable;
        FD_ZERO(&readable);
        FD_SET(listener_, &readable);
        if (client_ != INVALID_SOCKET) FD_SET(client_, &readable);
        timeval zero{0, 0};
        if (select(0, &readable, nullptr, nullptr, &zero) <= 0) return false;
        bool changed = false;
        // OBS never sends: a readable client socket means it closed or reset.
        if (client_ != INVALID_SOCKET && FD_ISSET(client_, &readable)) {
            char scratch[512];
            const int got = recv(client_, scratch, sizeof(scratch), 0);
            if (got == 0 || (got == SOCKET_ERROR && WSAGetLastError() != WSAEWOULDBLOCK)) {
                log_line(stdout, "INFO: OBS disconnected from tcp://127.0.0.1:%u\n", kPort);
                Disconnect();
                changed = true;
            }
        }
        if (FD_ISSET(listener_, &readable)) {
            const SOCKET accepted = accept(listener_, nullptr, nullptr);
            if (accepted != INVALID_SOCKET) {
                u_long nonBlocking = 1;
                ioctlsocket(accepted, FIONBIO, &nonBlocking);
                const BOOL noDelay = TRUE;
                setsockopt(accepted, IPPROTO_TCP, TCP_NODELAY,
                           reinterpret_cast<const char*>(&noDelay), sizeof(noDelay));
                setsockopt(accepted, SOL_SOCKET, SO_SNDBUF,
                           reinterpret_cast<const char*>(&kSendBufferBytes), sizeof(kSendBufferBytes));
                if (client_ != INVALID_SOCKET) Disconnect();
                client_ = accepted;
                log_line(stdout, "INFO: OBS connected to tcp://127.0.0.1:%u; starting at the next HEVC keyframe\n",
                         kPort);
                decoder_cap_.OnClientAccepted(accepted, kPort);
                changed = true;
            }
        }
        return changed;
    }

    bool Connected() const { return client_ != INVALID_SOCKET; }

    // Listens before the first frame, so OBS can connect while the phone is
    // not streaming yet. Retried by Poll() if it fails.
    void EnsureListening() {
        if (listener_ == INVALID_SOCKET) Listen();
    }

    // Sends what the socket takes, waiting up to `waitUs` for room. Windows
    // buffers only ~0.3 MB on loopback, so a 1-2 MB 4K keyframe needs OBS to
    // read while it is sent; the short wait covers OBS being mid-decode. The
    // rest goes out on the next frame. Returns false if the client failed; it
    // is then closed.
    bool Flush(ObsTcpSendQueue& queue, int64_t waitUs = 0) {
        const auto deadline = std::chrono::steady_clock::now() + std::chrono::microseconds(waitUs);
        while (client_ != INVALID_SOCKET && queue.Size() > 0) {
            const size_t chunk = std::min<size_t>(queue.Size(), 1u << 20);
            const int sent = send(client_, reinterpret_cast<const char*>(queue.Data()),
                                  static_cast<int>(chunk), 0);
            if (sent > 0) {
                queue.Consume(static_cast<size_t>(sent));
                decoder_cap_.OnBytesSent();
                continue;
            }
            if (sent == SOCKET_ERROR && WSAGetLastError() == WSAEWOULDBLOCK) {
                const auto left = std::chrono::duration_cast<std::chrono::microseconds>(
                    deadline - std::chrono::steady_clock::now()).count();
                if (left <= 0) return true;
                fd_set writable;
                FD_ZERO(&writable);
                FD_SET(client_, &writable);
                timeval timeout{0, static_cast<long>(left)};
                if (select(0, nullptr, &writable, nullptr, &timeout) <= 0) return true;
                continue;
            }
            log_line(stdout, "INFO: OBS connection lost (send error %d)\n", WSAGetLastError());
            Disconnect();
            return false;
        }
        return true;
    }

    void Disconnect() {
        decoder_cap_.Restore();
        if (client_ == INVALID_SOCKET) return;
        closesocket(client_);
        client_ = INVALID_SOCKET;
    }

    // --no-obs-thread-cap: leave OBS's CPU affinity alone.
    void DisableDecoderCap() { decoder_cap_.Disable(); }
    // No frames are coming (the phone session ended): restore OBS now rather
    // than at the next frame.
    void ReleaseDecoderCap() { decoder_cap_.Restore(); }

private:
    // Retried at most once a second on failure (port in use): the receiver
    // keeps streaming and never exits over OBS.
    bool Listen() {
        const auto now = std::chrono::steady_clock::now();
        if (now < next_listen_attempt_) return false;
        next_listen_attempt_ = now + std::chrono::seconds(1);
        const SOCKET listener = socket(AF_INET, SOCK_STREAM, IPPROTO_TCP);
        if (listener == INVALID_SOCKET) return false;
        // Another process may not take the port over while we listen.
        const BOOL exclusive = TRUE;
        setsockopt(listener, SOL_SOCKET, SO_EXCLUSIVEADDRUSE,
                   reinterpret_cast<const char*>(&exclusive), sizeof(exclusive));
        sockaddr_in address{};
        address.sin_family = AF_INET;
        address.sin_port = htons(kPort);
        address.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
        u_long nonBlocking = 1;
        if (bind(listener, reinterpret_cast<const sockaddr*>(&address), sizeof(address)) != 0 ||
            listen(listener, 1) != 0 || ioctlsocket(listener, FIONBIO, &nonBlocking) != 0) {
            const bool first = !reported_listen_failure_;
            reported_listen_failure_ = true;
            if (first) {
                log_line(stderr, "ERROR: cannot listen on tcp://127.0.0.1:%u (error %d); retrying every second\n",
                         kPort, WSAGetLastError());
            }
            closesocket(listener);
            return false;
        }
        listener_ = listener;
        reported_listen_failure_ = false;
        log_line(stdout, "INFO: OBS relay listening; Media Source input=tcp://127.0.0.1:%u format=mpegts\n",
                 kPort);
        return true;
    }

    SOCKET listener_ = INVALID_SOCKET;
    SOCKET client_ = INVALID_SOCKET;
    ObsDecoderThreadCapper decoder_cap_{};
    bool reported_listen_failure_ = false;
    std::chrono::steady_clock::time_point next_listen_attempt_{};
};

// OBS Media Source officially accepts MPEG-TS over UDP.  This relay keeps
// iPhone HEVC compressed until it reaches OBS; no frame is mapped or copied on
// the CPU.  OBS owns the hardware decode on the selected Radeon adapter.
// UseTcp() switches the sink to ObsTcpEndpoint (--obs-tcp).
class ObsUdpRelay final {
public:
    static constexpr const char* kUrl = "udp://127.0.0.1:12346?pkt_size=1316";
    // The flow control keeps the TCP queue to about one keyframe plus 100 ms.
    // This cap only guards memory if that ever fails; the client is dropped.
    static constexpr size_t kMaxTcpQueueBytes = 16u * 1024u * 1024u;
    static constexpr int kTcpIoBufferBytes = 64 * 1024;
    // Bounded: the phone receive loop runs on this thread (16.7 ms per frame).
    static constexpr int64_t kTcpSendWaitUs = 4'000;

    ObsUdpRelay() = default;
    ObsUdpRelay(const ObsUdpRelay&) = delete;             // owns FFmpeg contexts
    ObsUdpRelay& operator=(const ObsUdpRelay&) = delete;

    ~ObsUdpRelay() {
        Close();
        av_packet_free(&out_packet_);
    }

    // The first Open failed: keep running and let the recovery
    // gate reopen the muxer on the next decoder-join AU.
    void ArmRecovery() {
        recovery_gate_.OnReopenFailure();
        next_reopen_attempt_ = std::chrono::steady_clock::now();
    }

    // Write MPEG-TS to the OBS TCP client instead of UDP. Call before Open.
    void UseTcp() { tcp_ = true; }
    void DisableObsDecoderCap() { tcp_endpoint_.DisableDecoderCap(); }
    void ReleaseObsDecoderCap() { tcp_endpoint_.ReleaseDecoderCap(); }
    bool IsTcp() const { return tcp_; }

    bool Open(bool isRecovery) {
        // Every open starts from a fully released FFmpeg context. This also
        // makes a failed recovery attempt safe to retry on a later IDR.
        Close(false);
        int status = avformat_alloc_output_context2(&context_, nullptr, "mpegts", tcp_ ? nullptr : kUrl);
        if (status < 0 || !context_) return Report("avformat_alloc_output_context2", status);
        stream_ = avformat_new_stream(context_, nullptr);
        if (!stream_) {
            const bool reported = Report("avformat_new_stream", AVERROR(ENOMEM));
            Close(false);
            return reported;
        }
        stream_->codecpar->codec_type = AVMEDIA_TYPE_VIDEO;
        stream_->codecpar->codec_id = AV_CODEC_ID_HEVC;
        stream_->codecpar->width = width_;
        stream_->codecpar->height = height_;
        stream_->avg_frame_rate = AVRational{60, 1};
        AVDictionary* options = nullptr;
        av_dict_set(&options, "pat_period", "0.1", 0);
        av_dict_set(&options, "muxdelay", "0", 0);
        av_dict_set(&options, "muxpreload", "0", 0);
        av_dict_set(&options, "flush_packets", "1", 0);
        if (isRecovery) {
            av_dict_set(&options, "mpegts_flags", "+initial_discontinuity", 0);
        }
        if (tcp_) tcp_endpoint_.EnsureListening();
        status = tcp_ ? OpenTcpIo() : avio_open2(&context_->pb, kUrl, AVIO_FLAG_WRITE, nullptr, nullptr);
        if (status < 0) {
            av_dict_free(&options);
            const bool reported = Report("avio_open2", status);
            Close(false);
            return reported;
        }
        status = avformat_write_header(context_, &options);
        av_dict_free(&options);
        if (status < 0) {
            const bool reported = Report("avformat_write_header", status);
            Close(false);
            return reported;
        }
        header_written_ = true;
        muxer_time_base_ = stream_->time_base;
        if (!tcp_) {
            log_line(stdout, "INFO: OBS relay ready; Media Source input=%s format=mpegts tb=%d/%d\n",
                   kUrl, muxer_time_base_.num, muxer_time_base_.den);
        }
        return true;
    }

    // `arrivalUs` is the PC steady clock when the frame finished arriving; it
    // sets the OBS timeline. The phone timestamp is only diagnostics.
    RelayWriteResult Write(const AVPacket& source, uint64_t arrivalUs,
                           const HevcAccessUnitInfo& accessUnit) {
        if (tcp_ && !AdmitTcpFrame(arrivalUs, accessUnit.IsDecoderJoinPoint())) {
            return RelayWriteResult::GateDrop;
        }
        bool reopenedForThisWrite = false;
        // The stream size can change between sessions (quality presets). Re-read
        // it from the SPS only at join points (about every 1 s): no allocation,
        // and a log line only when the size actually changes.
        if (accessUnit.IsDecoderJoinPoint()) {
            int w = 0;
            int h = 0;
            if (HevcAccessUnitDimensions(source.data, static_cast<size_t>(source.size), &w, &h) &&
                (w != width_ || h != height_)) {
                width_ = w;
                height_ = h;
                log_line(stdout, "INFO: stream size %dx%d\n", w, h);
                if (!Open(true)) {
                    // Retry on the next join point through the recovery gate,
                    // which reopens with the size recorded above.
                    recovery_gate_.OnReopenFailure();
                    next_reopen_attempt_ = std::chrono::steady_clock::now() + std::chrono::seconds(1);
                    return RelayWriteResult::Failed;
                }
            }
        }
        const RelayRecoveryAction action = recovery_gate_.BeforeWrite(
            accessUnit.IsDecoderJoinPoint());
        if (action == RelayRecoveryAction::Drop) return RelayWriteResult::GateDrop;
        if (action == RelayRecoveryAction::ReopenAndWrite) {
            const auto now = std::chrono::steady_clock::now();
            if (now < next_reopen_attempt_) return RelayWriteResult::GateDrop;
            if (!Open(true)) {
                recovery_gate_.OnReopenFailure();
                next_reopen_attempt_ = now + std::chrono::seconds(1);
                return RelayWriteResult::Failed;
            }
            recovery_gate_.OnReopenSuccess();
            reopenedForThisWrite = true;
        }
        if (!context_ || !stream_) return RelayWriteResult::Failed;
        uint64_t relativeUs = arrival_clock_.Stamp(arrivalUs);
        // TCP: no forward jump over frames dropped while OBS was not reading.
        if (tcp_) relativeUs = tcp_flow_.MapTimelineUs(relativeUs, kNominalFrameDurationUs);
        // One packet reused for every write: av_interleaved_write_frame takes
        // the reference and leaves the packet blank, so nothing is allocated per frame.
        if (!out_packet_) out_packet_ = av_packet_alloc();
        AVPacket* packet = out_packet_;
        if (!packet || av_packet_ref(packet, &source) < 0) {
            if (packet) av_packet_unref(packet);
            if (reopenedForThisWrite) {
                next_reopen_attempt_ = std::chrono::steady_clock::now() + std::chrono::seconds(1);
            }
            return RelayWriteResult::Failed;
        }
        packet->stream_index = stream_->index;
        const int64_t candidatePts = av_rescale_q(static_cast<int64_t>(relativeUs),
                                                   AVRational{1, 1'000'000}, muxer_time_base_);
        packet->pts = last_mux_pts_ == AV_NOPTS_VALUE
            ? candidatePts : std::max(candidatePts, last_mux_pts_ + 1);
        packet->dts = packet->pts;
        last_mux_pts_ = packet->pts;
        packet->duration = av_rescale_q(static_cast<int64_t>(kNominalFrameDurationUs),
                                        AVRational{1, 1'000'000}, muxer_time_base_);
        if (accessUnit.hasIdr) packet->flags |= AV_PKT_FLAG_KEY;
        const int status = av_interleaved_write_frame(context_, packet);
        av_packet_unref(packet);
        if (tcp_) SendTcp();  // now, not on the next frame: every ms is latency
        if (status >= 0) {
            recovery_gate_.OnWriteSuccess();
            if (reopenedForThisWrite) {
                log_line(stdout, "INFO: OBS relay recovered on fresh HEVC decoder-join AU\n");
            }
            return RelayWriteResult::Written;
        }
        if (reopenedForThisWrite) {
            next_reopen_attempt_ = std::chrono::steady_clock::now() + std::chrono::seconds(1);
        }
        if (recovery_gate_.OnWriteFailure()) {
            log_line(stderr,
                    "WARN: OBS relay write failed %u consecutive times; "
                    "waiting for HEVC decoder-join AU to reopen\n",
                    RelayRecoveryGate::kConsecutiveFailureThreshold);
            Close(false);
            if (!reopenedForThisWrite) {
                next_reopen_attempt_ = std::chrono::steady_clock::now();
            }
            return RelayWriteResult::Failed;
        }
        ReportWriteFailure(status);
        return RelayWriteResult::Failed;
    }

private:
    // Decides, before muxing, whether this AU goes to the OBS TCP client.
    // A new client gets a fresh muxer (PAT/PMT first) at the next join point.
    // When OBS stops reading, queued frames are dropped instead of delivered
    // late, and the relay resumes on a join point once OBS reads again.
    bool AdmitTcpFrame(uint64_t arrivalUs, bool joinPoint) {
        // Reset before flushing: bytes muxed for an earlier client (or before
        // any client) end mid-stream and must never reach a new one.
        if (tcp_endpoint_.Poll()) ResetTcpClient();
        if (tcp_endpoint_.Connected() && !tcp_endpoint_.Flush(tcp_queue_)) ResetTcpClient();
        const bool backlogged = tcp_queue_.IsBacklogged(arrivalUs, ObsTcpFlowControl::kMaxBacklogUs);
        const bool wasStalled = tcp_flow_.Stalled();
        const uint64_t droppedBefore = tcp_flow_.DroppedFrames();
        const ObsTcpAction action = tcp_flow_.OnFrame(tcp_endpoint_.Connected(), backlogged, joinPoint);
        if (backlogged) tcp_queue_.DropUnsentFrames();
        if (!wasStalled && tcp_flow_.Stalled()) {
            stall_dropped_base_ = droppedBefore;
            log_line(stderr, "WARN: OBS stopped reading (source hidden or busy); dropping frames "
                             "instead of queueing them\n");
        } else if (wasStalled && !tcp_flow_.Stalled() && action == ObsTcpAction::Write) {
            log_line(stdout, "INFO: OBS reading again; resumed live at an HEVC keyframe after %llu dropped frames\n",
                     static_cast<unsigned long long>(tcp_flow_.DroppedFrames() - stall_dropped_base_));
        }
        if (action == ObsTcpAction::Drop) return false;
        tcp_queue_.BeginFrame(arrivalUs);
        return true;
    }

    // The client attached, changed, or failed: the next written AU is a join
    // point muxed by a fresh muxer, so the client starts with PAT/PMT.
    void ResetTcpClient() {
        Close(false);
        tcp_queue_.Clear();  // after Close: its flush lands in the queue
        tcp_flow_.OnClientChanged();
        // The recovery gate reopens the muxer on the next join point.
        recovery_gate_.OnReopenFailure();
        next_reopen_attempt_ = std::chrono::steady_clock::now();
    }

    void SendTcp() {
        // Wait for room only while OBS reads; a stalled OBS costs nothing.
        const int64_t waitUs = tcp_flow_.Stalled() ? 0 : kTcpSendWaitUs;
        if (!tcp_endpoint_.Flush(tcp_queue_, waitUs)) {
            // Flush closed the client: frames now drop before muxing until
            // Poll accepts a new one, which resets the muxer.
            tcp_queue_.Clear();
            return;
        }
        if (tcp_queue_.Size() > kMaxTcpQueueBytes) {
            log_line(stderr, "WARN: OBS TCP queue over %zu bytes; dropping the client\n", kMaxTcpQueueBytes);
            tcp_endpoint_.Disconnect();
            tcp_queue_.Clear();
        }
    }

    // A custom AVIO whose bytes land in tcp_queue_. FFmpeg owns the buffer
    // after this call; Close frees both.
    int OpenTcpIo() {
        auto* buffer = static_cast<unsigned char*>(av_malloc(kTcpIoBufferBytes));
        if (!buffer) return AVERROR(ENOMEM);
        context_->pb = avio_alloc_context(buffer, kTcpIoBufferBytes, 1, this, nullptr,
                                          &ObsUdpRelay::OnTcpMuxBytes, nullptr);
        if (!context_->pb) {
            av_free(buffer);
            return AVERROR(ENOMEM);
        }
        return 0;
    }

    static int OnTcpMuxBytes(void* opaque, const uint8_t* data, int size) {
        if (size > 0) static_cast<ObsUdpRelay*>(opaque)->tcp_queue_.Append(data, static_cast<size_t>(size));
        return size;
    }

    bool ReportWriteFailure(int status) {
        const auto now = std::chrono::steady_clock::now();
        if (now >= next_write_error_log_) {
            next_write_error_log_ = now + std::chrono::seconds(5);
            return Report("av_interleaved_write_frame", status);
        }
        return false;
    }

    bool Report(const char* operation, int status) {
        char text[AV_ERROR_MAX_STRING_SIZE]{};
        av_strerror(status, text, sizeof(text));
        log_line(stderr, "ERROR: OBS relay %s failed: %s (%d)\n", operation, text, status);
        return false;
    }

    void Close(bool writeTrailer = true) noexcept {
        if (!context_) return;
        if (writeTrailer && header_written_ && context_->pb) {
            av_write_trailer(context_);
        }
        if (context_->pb) {
            if (tcp_) {
                avio_flush(context_->pb);
                av_freep(&context_->pb->buffer);
                avio_context_free(&context_->pb);
            } else {
                avio_closep(&context_->pb);
            }
        }
        avformat_free_context(context_);
        context_ = nullptr;
        stream_ = nullptr;
        header_written_ = false;
    }

    AVFormatContext* context_ = nullptr;
    AVStream* stream_ = nullptr;
    bool header_written_ = false;
    int width_ = 3840;
    int height_ = 2160;
    AVRational muxer_time_base_{1, 90'000};
    ArrivalTimestampClock arrival_clock_{};
    RelayRecoveryGate recovery_gate_{};
    int64_t last_mux_pts_ = AV_NOPTS_VALUE;
    AVPacket* out_packet_ = nullptr;
    std::chrono::steady_clock::time_point next_write_error_log_{};
    std::chrono::steady_clock::time_point next_reopen_attempt_{};
    // The --obs-tcp sink. Close() in the destructor writes the trailer into
    // tcp_queue_; members outlive the destructor body, so that is safe.
    bool tcp_ = false;
    ObsTcpSendQueue tcp_queue_{};
    ObsTcpFlowControl tcp_flow_{};
    ObsTcpEndpoint tcp_endpoint_{};
    uint64_t stall_dropped_base_ = 0;
};
