#include <algorithm>
#include <atomic>
#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <map>
#include <memory>
#include <set>
#include <thread>
#include <vector>

#if defined(_WIN32)
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <windows.h>
#include <tlhelp32.h>
#endif

#include "common/clock.hpp"
#include "common/image.hpp"
#include "net/packet.hpp"
#include "net/video_sender.hpp"
#include "sources/test_pattern.hpp"
#include "video/multicam_manager.hpp"

namespace {

int current_process_thread_count() {
#if defined(_WIN32)
    const DWORD pid = GetCurrentProcessId();
    HANDLE snap = CreateToolhelp32Snapshot(TH32CS_SNAPTHREAD, 0);
    if (snap == INVALID_HANDLE_VALUE) return -1;
    THREADENTRY32 te{};
    te.dwSize = sizeof(te);
    int count = 0;
    if (Thread32First(snap, &te)) {
        do {
            if (te.th32OwnerProcessID == pid) ++count;
        } while (Thread32Next(snap, &te));
    }
    CloseHandle(snap);
    return count;
#else
    return 0;
#endif
}

bool check_wire_stream_id_compat() {
    uint8_t dgram[128]{};
    const uint8_t payload[8] = {1, 2, 3, 4, 5, 6, 7, 8};

    // 1. Legacy LVSP v1 (stream_id == 0): bit15 of offset 14 MUST be 0
    lv::PacketHeader h0{};
    h0.type = lv::PacketType::kVideoSlice;
    h0.flags = lv::kFlagHasCrc;
    h0.frame_id = 10;
    h0.slice_id = 0;
    h0.total_slices = 4;
    h0.stream_id = 0;
    h0.frag_index = 0;
    h0.frag_count = 1;
    const size_t n0 = lv::write_packet(dgram, sizeof(dgram), h0, payload, sizeof(payload));
    if (n0 != lv::kPacketHeaderSize + sizeof(payload)) return false;
    const uint16_t raw0 = uint16_t(dgram[14]) | (uint16_t(dgram[15]) << 8u);
    if (raw0 != 4u) return false;

    lv::PacketHeader o0{};
    if (lv::parse_packet(dgram, n0, o0) != lv::PacketParseStatus::kOk) return false;
    if (o0.stream_id != 0u || o0.total_slices != 4u) return false;

    // 2. Multi-stream LVSP (stream_id = 1..127): bit15 == 1, header stays 28 bytes
    for (uint16_t sid = 1; sid <= 9; ++sid) {
        lv::PacketHeader h{};
        h.type = lv::PacketType::kVideoSlice;
        h.flags = lv::kFlagHasCrc;
        h.frame_id = 100u + sid;
        h.slice_id = 1;
        h.total_slices = 4;
        h.stream_id = sid;
        h.frag_index = 0;
        h.frag_count = 1;
        const size_t n = lv::write_packet(dgram, sizeof(dgram), h, payload, sizeof(payload));
        if (n != lv::kPacketHeaderSize + sizeof(payload)) return false;
        lv::PacketHeader out{};
        if (lv::parse_packet(dgram, n, out) != lv::PacketParseStatus::kOk) return false;
        if (out.stream_id != sid || out.total_slices != 4u) return false;
    }
    return true;
}

}  // namespace

int main() {
    if (!check_wire_stream_id_compat()) {
        std::fprintf(stderr, "[FAIL] LVSP stream_id wire compatibility check failed\n");
        return 1;
    }

    constexpr int kNumStreams = 9;
    lv::MultiCamConfig mcfg;
    mcfg.bind_ip = "127.0.0.1";
    mcfg.base_port = 0;  // Ephemeral loopback port (never collides with :5006)
    mcfg.port_mode = lv::MultiCamPortMode::kSingleDemux;
    mcfg.max_slots = 12;
    mcfg.auto_assign = true;
    mcfg.publish_video_bus = false;
    mcfg.video_delay_ms = 10;
    mcfg.video_fixed_delay = true;

    lv::MultiCamManager mgr;
    if (!mgr.start(mcfg)) {
        std::fprintf(stderr, "[FAIL] MultiCamManager failed to start\n");
        return 1;
    }
    const uint16_t port = mgr.base_port();

    auto make_sender = [&](uint16_t sid) -> std::unique_ptr<lv::UdpSender> {
        lv::SenderConfig scfg;
        scfg.dest_ip = "127.0.0.1";
        scfg.dest_port = port;
        scfg.threads = 1;
        scfg.codec = lv::VideoCodecId::kLanVidDct;
        scfg.stream_id = sid;
        auto s = std::make_unique<lv::UdpSender>(scfg);
        if (!s->init()) return nullptr;
        return s;
    };

    std::vector<std::unique_ptr<lv::UdpSender>> senders(kNumStreams);
    for (int i = 0; i < kNumStreams; ++i) {
        senders[i] = make_sender(uint16_t(i + 1));
        if (!senders[i]) {
            std::fprintf(stderr, "[FAIL] Failed to init sender %d\n", i + 1);
            return 1;
        }
    }

    lv::CodecParams cp;
    cp.width = 160;
    cp.height = 90;
    cp.quality = 75;
    lv::Image img;
    img.allocate(cp.width, cp.height, lv::PixelOrder::kBGRA);

    uint32_t fids[kNumStreams]{};

    // Phase 1: All 9 streams transmit from 127.0.0.1 into the single UDP port.
    for (int round = 0; round < 6; ++round) {
        for (int i = 0; i < kNumStreams; ++i) {
            lv::generate_test_frame(img, uint32_t(i * 100 + round));
            if (!senders[i]->send_frame(img, cp, ++fids[i], lv::now_us32())) {
                std::fprintf(stderr, "[FAIL] Phase 1 send_frame failed for stream %d\n", i + 1);
                return 1;
            }
        }
        std::this_thread::sleep_for(std::chrono::milliseconds(15));
    }
    std::this_thread::sleep_for(std::chrono::milliseconds(80));

    // Record initial (stream_id -> slot_index) mapping.
    std::map<uint16_t, int> initial_map;
    for (const auto& info : mgr.slots()) {
        if (info.bound && info.stream_id != 0u) {
            initial_map[info.stream_id] = info.index;
        }
    }
    if (initial_map.size() != size_t(kNumStreams)) {
        std::fprintf(stderr, "[FAIL] Expected %d bound streams after Phase 1, got %zu\n",
                     kNumStreams, initial_map.size());
        return 1;
    }

    // Phase 2: Inject 600 ms silence pause on streams 2, 5, and 8 while others keep transmitting!
    const std::set<int> paused_indices = {1, 4, 7};  // 0-based for stream_id 2, 5, 8
    const auto pause_t0 = std::chrono::steady_clock::now();
    while (std::chrono::duration_cast<std::chrono::milliseconds>(
               std::chrono::steady_clock::now() - pause_t0)
               .count() < 600) {
        for (int i = 0; i < kNumStreams; ++i) {
            if (paused_indices.count(i) > 0) continue;
            lv::generate_test_frame(img, uint32_t(i * 100 + int(fids[i])));
            (void)senders[i]->send_frame(img, cp, ++fids[i], lv::now_us32());
        }
        std::this_thread::sleep_for(std::chrono::milliseconds(25));
    }

    // Snapshot frame counts before resuming paused streams.
    uint64_t frames_before_resume[kNumStreams]{};
    for (int i = 0; i < kNumStreams; ++i) {
        const int slot_idx = initial_map[uint16_t(i + 1)];
        frames_before_resume[i] = mgr.slot_info(uint32_t(slot_idx)).frames;
    }

    // Phase 3: Resume streams 2, 5, and 8 from fresh UDP sockets (new source ports, same stream_id)
    // to prove (ip_be, stream_id) rebinds cleanly without hijacking or merging any other slot!
    for (int idx : paused_indices) {
        senders[idx] = make_sender(uint16_t(idx + 1));
        if (!senders[idx]) {
            std::fprintf(stderr, "[FAIL] Failed to recreate paused sender %d\n", idx + 1);
            return 1;
        }
        fids[idx] = 0;  // Restarted frame_id = 0 after reconnect
    }

    for (int round = 0; round < 6; ++round) {
        for (int i = 0; i < kNumStreams; ++i) {
            lv::generate_test_frame(img, uint32_t(i * 100 + round + 50));
            (void)senders[i]->send_frame(img, cp, ++fids[i], lv::now_us32());
        }
        std::this_thread::sleep_for(std::chrono::milliseconds(15));
    }
    std::this_thread::sleep_for(std::chrono::milliseconds(100));

    const int threads_active = current_process_thread_count();

    // Verify 0 slot merges/hijacks and 9/9 distinct streams preserved!
    std::map<uint16_t, int> final_map;
    std::set<int> used_slots;
    int merges_or_hijacks = 0;
    for (const auto& info : mgr.slots()) {
        if (!info.bound) continue;
        if (info.stream_id < 1u || info.stream_id > uint16_t(kNumStreams)) {
            ++merges_or_hijacks;
            continue;
        }
        final_map[info.stream_id] = info.index;
        used_slots.insert(info.index);
        if (initial_map[info.stream_id] != info.index) {
            std::fprintf(stderr, "[FAIL] stream_id %u moved from slot %d to slot %d!\n",
                         unsigned(info.stream_id), initial_map[info.stream_id], info.index);
            ++merges_or_hijacks;
        }
        if (info.frames <= frames_before_resume[info.stream_id - 1]) {
            std::fprintf(stderr, "[FAIL] stream_id %u (slot %d) did not receive frames after resume (%llu <= %llu)\n",
                         unsigned(info.stream_id), info.index,
                         static_cast<unsigned long long>(info.frames),
                         static_cast<unsigned long long>(frames_before_resume[info.stream_id - 1]));
            return 1;
        }
    }

    mgr.stop();

    if (merges_or_hijacks != 0 || final_map.size() != size_t(kNumStreams) ||
        used_slots.size() != size_t(kNumStreams)) {
        std::fprintf(stderr,
                     "[FAIL] Multi-stream certification failed: distinct=%zu/%d, slots=%zu, merges=%d\n",
                     final_map.size(), kNumStreams, used_slots.size(), merges_or_hijacks);
        return 1;
    }

    if (threads_active > 96) {
        std::fprintf(stderr, "[FAIL] Runaway thread count detected: %d (> 96)\n", threads_active);
        return 1;
    }

    std::printf("[PASS] test_multistream_9slots_same_ip_and_threads: 9/9 distinct streams preserved, "
                "0 slot merges/hijacks across 600 ms pauses (2,5,8), threads=%d\n",
                threads_active);
    return 0;
}
