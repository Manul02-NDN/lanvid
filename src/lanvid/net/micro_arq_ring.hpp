#pragma once
// Preallocated 4-Frame Selective Micro-ARQ TX Packet Ring (ARCH-03).
// Hard-RT Law: allocates once on construction; store_packet() and lookup_packet() perform
// ZERO heap allocations (rt_alloc == 0).

#include <cstddef>
#include <cstdint>
#include <cstring>
#include <memory>

namespace lv {

class LvMicroArqTxRing {
public:
    static constexpr size_t kFrameSlots = 4;
    static constexpr size_t kMaxPacketsPerFrame = 384;
    static constexpr size_t kMaxPacketBytes = 1500;

    struct PacketEntry {
        uint16_t slice_id = 0;
        uint16_t frag_index = 0;
        uint16_t len = 0;
        uint8_t valid = 0;
        uint8_t reserved = 0;
        uint8_t data[kMaxPacketBytes]{};
    };

    struct FrameSlot {
        uint32_t frame_id = 0;
        bool active = false;
        bool direct_indexed = true;
        uint16_t count = 0;
        PacketEntry packets[kMaxPacketsPerFrame]{};
    };

    LvMicroArqTxRing() : slots_(std::make_unique<FrameSlot[]>(kFrameSlots)) {}

    LvMicroArqTxRing(const LvMicroArqTxRing&) = delete;
    LvMicroArqTxRing& operator=(const LvMicroArqTxRing&) = delete;

    // Resets all slots without allocating or freeing memory.
    void reset() noexcept {
        if (!slots_) return;
        for (size_t i = 0; i < kFrameSlots; ++i) {
            slots_[i].active = false;
            slots_[i].frame_id = 0;
            slots_[i].direct_indexed = true;
            slots_[i].count = 0;
        }
    }

    // Stores one serialized LVSP datagram for potential selective retransmission (rt_alloc == 0).
    void store_packet(uint32_t frame_id, uint16_t slice_id, uint16_t frag_index,
                      const uint8_t* dgram, size_t len) noexcept {
        if (!slots_ || !dgram || len == 0 || len > kMaxPacketBytes) return;
        FrameSlot& slot = slots_[frame_id & (kFrameSlots - 1)];
        if (!slot.active || slot.frame_id != frame_id) {
            slot.active = true;
            slot.frame_id = frame_id;
            slot.direct_indexed = (slice_id == 0);
            slot.count = 0;
            for (size_t i = 0; i < kMaxPacketsPerFrame; ++i) {
                slot.packets[i].valid = 0;
            }
        }

        if (slot.direct_indexed && slice_id == 0 && frag_index < kMaxPacketsPerFrame) {
            PacketEntry& e = slot.packets[frag_index];
            e.slice_id = slice_id;
            e.frag_index = frag_index;
            e.len = uint16_t(len);
            std::memcpy(e.data, dgram, len);
            if (!e.valid) {
                e.valid = 1;
                if (slot.count < kMaxPacketsPerFrame) ++slot.count;
            }
            return;
        }

        // Multi-slice fallback (e.g. DCT): switch slot to linear scan if needed.
        if (slot.direct_indexed) {
            slot.direct_indexed = false;
            // Compact any previously direct-indexed entries to [0..compact_n)
            uint16_t compact_n = 0;
            for (size_t i = 0; i < kMaxPacketsPerFrame; ++i) {
                if (slot.packets[i].valid) {
                    if (compact_n != i) {
                        slot.packets[compact_n] = slot.packets[i];
                        slot.packets[i].valid = 0;
                    }
                    ++compact_n;
                }
            }
            slot.count = compact_n;
        }

        // Overwrite existing entry or append up to kMaxPacketsPerFrame.
        for (uint16_t i = 0; i < slot.count; ++i) {
            PacketEntry& e = slot.packets[i];
            if (e.valid && e.slice_id == slice_id && e.frag_index == frag_index) {
                e.len = uint16_t(len);
                std::memcpy(e.data, dgram, len);
                return;
            }
        }
        if (slot.count < kMaxPacketsPerFrame) {
            PacketEntry& e = slot.packets[slot.count++];
            e.slice_id = slice_id;
            e.frag_index = frag_index;
            e.len = uint16_t(len);
            e.valid = 1;
            std::memcpy(e.data, dgram, len);
        }
    }

    // Looks up a previously stored datagram (rt_alloc == 0). Returns nullptr if not present.
    const uint8_t* lookup_packet(uint32_t frame_id, uint16_t slice_id, uint16_t frag_index,
                                 size_t& out_len) const noexcept {
        out_len = 0;
        if (!slots_) return nullptr;
        const FrameSlot& slot = slots_[frame_id & (kFrameSlots - 1)];
        if (!slot.active || slot.frame_id != frame_id) return nullptr;

        if (slot.direct_indexed && slice_id == 0 && frag_index < kMaxPacketsPerFrame) {
            const PacketEntry& e = slot.packets[frag_index];
            if (e.valid && e.len > 0) {
                out_len = e.len;
                return e.data;
            }
            return nullptr;
        }

        for (uint16_t i = 0; i < slot.count; ++i) {
            const PacketEntry& e = slot.packets[i];
            if (e.valid && e.slice_id == slice_id && e.frag_index == frag_index && e.len > 0) {
                out_len = e.len;
                return e.data;
            }
        }
        return nullptr;
    }

private:
    std::unique_ptr<FrameSlot[]> slots_;
};

}  // namespace lv
