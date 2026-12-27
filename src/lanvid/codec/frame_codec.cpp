#include "codec/frame_codec.hpp"

#include <atomic>
#include <cstring>

namespace lv {

void FrameCodec::ensure_workers(uint32_t slots) {
    if (workers_.size() < slots) workers_.resize(slots);
}

const QuantTables& FrameCodec::quant_for(int quality, bool shadow_protect) {
    if (qt_quality_ != quality || qt_shadow_ != shadow_protect) {
        if (shadow_protect) build_quant_tables_shadow(quality, qt_);
        else build_quant_tables(quality, qt_);
        qt_quality_ = quality;
        qt_shadow_ = shadow_protect;
    }
    return qt_;
}

void FrameCodec::ensure_temporal_ref(const CodecParams& params, const Geometry& g) {
    const int padded_h = ((params.height + g.mcu_h - 1) / g.mcu_h) * g.mcu_h;
    const int ys = g.padded_w;
    const int cs = g.padded_w >> g.sxs;
    const int ch = padded_h >> g.sys;
    if (prev_w_ != params.width || prev_h_ != params.height || prev_chroma_ != params.chroma ||
        prev_ys_ != ys || prev_cs_ != cs) {
        prev_y_.assign(size_t(ys) * size_t(padded_h), 0u);
        prev_cb_.assign(size_t(cs) * size_t(ch), 128u);
        prev_cr_.assign(size_t(cs) * size_t(ch), 128u);
        prev_w_ = params.width;
        prev_h_ = params.height;
        prev_ys_ = ys;
        prev_cs_ = cs;
        prev_chroma_ = params.chroma;
        prev_valid_ = false;
    }
}

TemporalRefSliceView FrameCodec::temporal_ref_for_slice(int slice_id, const Geometry& g) {
    TemporalRefSliceView v{};
    const int y0 = slice_id * g.slice_height;
    const int cy0 = y0 >> g.sys;
    v.prev_y = prev_y_.data() + size_t(y0) * size_t(prev_ys_);
    v.prev_cb = prev_cb_.data() + size_t(cy0) * size_t(prev_cs_);
    v.prev_cr = prev_cr_.data() + size_t(cy0) * size_t(prev_cs_);
    v.y_stride = prev_ys_;
    v.c_stride = prev_cs_;
    v.valid = prev_valid_;
    return v;
}

bool FrameCodec::encode(const Image& src, const CodecParams& params, EncodedFrame& out, ThreadPool* pool) {
    if (src.width != params.width || src.height != params.height) return false;
    Geometry g;
    if (!compute_geometry(params, g)) return false;

    const QuantTables& qt = quant_for(params.quality, params.low_light_prefilter);
    if (params.low_light_prefilter) ensure_temporal_ref(params, g);
    else prev_valid_ = false;
    const size_t cap = max_slice_bytes(g);
    const uint32_t slots = pool ? pool->slot_count() : 1u;
    ensure_workers(slots);

    out.params = params;
    out.geom = g;
    out.slices.resize(size_t(g.total_slices));

    auto work = [&](uint32_t id, uint32_t slot) {
        WorkerBuf& wb = workers_[slot];
        if (wb.out_buf.size() < cap) wb.out_buf.resize(cap);
        TemporalRefSliceView tref{};
        const TemporalRefSliceView* tref_ptr = nullptr;
        if (params.low_light_prefilter) {
            tref = temporal_ref_for_slice(int(id), g);
            tref_ptr = &tref;
        }
        const size_t n = encode_slice(src.data.data(), src.stride, params, g, qt, int(id), wb.scratch,
                                      wb.out_buf.data(), cap, src.order, tref_ptr);
        auto& dst_vec = out.slices[id];
        dst_vec.resize(n);  // preserves capacity across frames
        std::memcpy(dst_vec.data(), wb.out_buf.data(), n);
    };

    if (pool) {
        pool->parallel_for(uint32_t(g.total_slices), work);
    } else {
        for (uint32_t id = 0; id < uint32_t(g.total_slices); ++id) work(id, 0);
    }
    if (params.low_light_prefilter) prev_valid_ = true;
    return true;
}

bool FrameCodec::encode_streaming(const Image& src, const CodecParams& params, const SliceCallback& on_slice,
                                  ThreadPool* pool) {
    if (src.width != params.width || src.height != params.height) return false;
    Geometry g;
    if (!compute_geometry(params, g)) return false;

    const QuantTables& qt = quant_for(params.quality, params.low_light_prefilter);
    if (params.low_light_prefilter) ensure_temporal_ref(params, g);
    else prev_valid_ = false;
    const size_t cap = max_slice_bytes(g);
    const uint32_t slots = pool ? pool->slot_count() : 1u;
    ensure_workers(slots);

    auto work = [&](uint32_t id, uint32_t slot) {
        WorkerBuf& wb = workers_[slot];
        if (wb.out_buf.size() < cap) wb.out_buf.resize(cap);
        TemporalRefSliceView tref{};
        const TemporalRefSliceView* tref_ptr = nullptr;
        if (params.low_light_prefilter) {
            tref = temporal_ref_for_slice(int(id), g);
            tref_ptr = &tref;
        }
        const size_t n = encode_slice(src.data.data(), src.stride, params, g, qt, int(id), wb.scratch,
                                      wb.out_buf.data(), cap, src.order, tref_ptr);
        on_slice(int(id), g.total_slices, wb.out_buf.data(), n);
    };

    if (pool) {
        pool->parallel_for(uint32_t(g.total_slices), work);
    } else {
        for (uint32_t id = 0; id < uint32_t(g.total_slices); ++id) work(id, 0);
    }
    if (params.low_light_prefilter) prev_valid_ = true;
    return true;
}

bool FrameCodec::encode_streaming_yuv420(const Yuv420View& yuv, const CodecParams& params,
                                         const SliceCallback& on_slice, ThreadPool* pool) {
    if (!yuv.y || !yuv.u || !yuv.v || params.width <= 0 || params.height <= 0) return false;
    CodecParams p420 = params;
    p420.chroma = ChromaFormat::k420;
    Geometry g;
    if (!compute_geometry(p420, g)) return false;

    const QuantTables& qt = quant_for(p420.quality, p420.low_light_prefilter);
    if (p420.low_light_prefilter) ensure_temporal_ref(p420, g);
    else prev_valid_ = false;
    const size_t cap = max_slice_bytes(g);
    const uint32_t slots = pool ? pool->slot_count() : 1u;
    ensure_workers(slots);

    auto work = [&](uint32_t id, uint32_t slot) {
        WorkerBuf& wb = workers_[slot];
        if (wb.out_buf.size() < cap) wb.out_buf.resize(cap);
        TemporalRefSliceView tref{};
        const TemporalRefSliceView* tref_ptr = nullptr;
        if (p420.low_light_prefilter) {
            tref = temporal_ref_for_slice(int(id), g);
            tref_ptr = &tref;
        }
        const size_t n = encode_slice_yuv420(yuv, p420, g, qt, int(id), wb.scratch,
                                             wb.out_buf.data(), cap, tref_ptr);
        on_slice(int(id), g.total_slices, wb.out_buf.data(), n);
    };

    if (pool) {
        pool->parallel_for(uint32_t(g.total_slices), work);
    } else {
        for (uint32_t id = 0; id < uint32_t(g.total_slices); ++id) work(id, 0);
    }
    if (p420.low_light_prefilter) prev_valid_ = true;
    return true;
}

FrameDecodeResult FrameCodec::decode(const EncodedFrame& in, Image& dst, ThreadPool* pool) {
    if (dst.width != in.params.width || dst.height != in.params.height) {
        dst.allocate(in.params.width, in.params.height);
    }

    const uint32_t count = uint32_t(in.slices.size());
    const uint32_t slots = pool ? pool->slot_count() : 1u;
    ensure_workers(slots);

    std::atomic<int> ok{0};
    std::atomic<int> fail{0};

    auto work = [&](uint32_t id, uint32_t slot) {
        const auto& slice = in.slices[id];
        if (slice.empty()) {
            fail.fetch_add(1, std::memory_order_relaxed);
            return;
        }
        const DecodeStatus st = decode_slice(slice.data(), slice.size(), workers_[slot].scratch,
                                             dst.data.data(), dst.stride, dst.width, dst.height, nullptr,
                                             dst.order);
        if (st == DecodeStatus::kOk) ok.fetch_add(1, std::memory_order_relaxed);
        else fail.fetch_add(1, std::memory_order_relaxed);
    };

    if (pool) {
        pool->parallel_for(count, work);
    } else {
        for (uint32_t id = 0; id < count; ++id) work(id, 0);
    }
    return {ok.load(), fail.load()};
}

bool encode_frame(const Image& src, const CodecParams& params, EncodedFrame& out, ThreadPool* pool) {
    FrameCodec codec;
    return codec.encode(src, params, out, pool);
}

FrameDecodeResult decode_frame(const EncodedFrame& in, Image& dst, ThreadPool* pool) {
    FrameCodec codec;
    return codec.decode(in, dst, pool);
}

}  // namespace lv
