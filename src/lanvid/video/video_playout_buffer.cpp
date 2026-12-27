#include "video/video_playout_buffer.hpp"

#include <algorithm>
#include <cmath>
#include <cstring>
#include <vector>

namespace lv {

struct VideoPlayoutBuffer::FramePool : std::enable_shared_from_this<VideoPlayoutBuffer::FramePool> {
    static constexpr size_t kMaxPooled = 12;
    std::mutex mu;
    std::vector<std::unique_ptr<Image>> free_list;

    void clear() {
        std::lock_guard<std::mutex> lk(mu);
        free_list.clear();
    }

    std::shared_ptr<const Image> acquire_copy(const Image& src) {
        std::unique_ptr<Image> dst;
        {
            std::lock_guard<std::mutex> lk(mu);
            if (!free_list.empty()) {
                dst = std::move(free_list.back());
                free_list.pop_back();
            }
        }
        if (!dst) dst = std::make_unique<Image>();
        dst->width = src.width;
        dst->height = src.height;
        dst->stride = src.stride;
        dst->order = src.order;
        if (dst->data.size() != src.data.size()) {
            dst->data.resize(src.data.size());
        }
        if (!src.data.empty()) {
            std::memcpy(dst->data.data(), src.data.data(), src.data.size());
        }
        return wrap(std::move(dst));
    }

    std::shared_ptr<const Image> acquire_move(Image&& src) {
        auto dst = std::make_unique<Image>(std::move(src));
        return wrap(std::move(dst));
    }

    std::shared_ptr<const Image> wrap(std::unique_ptr<Image> img) {
        std::weak_ptr<FramePool> weak = shared_from_this();
        Image* raw = img.release();
        return std::shared_ptr<const Image>(raw, [weak](const Image* p) {
            auto* mut = const_cast<Image*>(p);
            if (auto pool = weak.lock()) {
                std::lock_guard<std::mutex> lk(pool->mu);
                if (pool->free_list.size() < kMaxPooled) {
                    pool->free_list.emplace_back(mut);
                    return;
                }
            }
            delete mut;
        });
    }
};

VideoPlayoutBuffer::VideoPlayoutBuffer() : pool_(std::make_shared<FramePool>()) {}

VideoPlayoutBuffer::VideoPlayoutBuffer(const VideoPlayoutConfig& cfg)
    : pool_(std::make_shared<FramePool>()) {
    set_config(cfg);
}

void VideoPlayoutBuffer::set_config(const VideoPlayoutConfig& cfg) {
    std::lock_guard<std::mutex> lk(mu_);
    cfg_ = cfg;
    cfg_.target_delay_ms = std::clamp<uint32_t>(cfg_.target_delay_ms, 5, 500);
    cfg_.adaptive_max_ms = std::clamp<uint32_t>(cfg_.adaptive_max_ms, cfg_.target_delay_ms, 500);
    cfg_.idr_rate_limit_ms = std::clamp<uint32_t>(cfg_.idr_rate_limit_ms, 100, 5000);
    cfg_.max_queue_frames = std::clamp<size_t>(cfg_.max_queue_frames, 8, 96);
    if (cfg_.fixed_delay_mode) {
        effective_delay_ms_ = double(cfg_.target_delay_ms);
    } else {
        effective_delay_ms_ = std::max(effective_delay_ms_, double(cfg_.target_delay_ms));
    }
}

void VideoPlayoutBuffer::set_delay(uint32_t delay_ms, bool fixed_mode) {
    std::lock_guard<std::mutex> lk(mu_);
    cfg_.target_delay_ms = std::clamp<uint32_t>(delay_ms, 5, 500);
    cfg_.adaptive_max_ms = std::clamp<uint32_t>(std::max(cfg_.adaptive_max_ms, cfg_.target_delay_ms), cfg_.target_delay_ms, 500);
    cfg_.fixed_delay_mode = fixed_mode;
    if (fixed_mode) {
        effective_delay_ms_ = double(cfg_.target_delay_ms);
    } else {
        effective_delay_ms_ = std::clamp(effective_delay_ms_, double(cfg_.target_delay_ms), double(cfg_.adaptive_max_ms));
    }
}

size_t VideoPlayoutBuffer::effective_max_queue_locked() const {
    // At 60 fps, 500 ms holds ~30 frames; keep generous headroom so static delays up to 500 ms never overflow!
    const size_t by_delay = size_t(std::ceil(effective_delay_ms_ * 0.075)) + 16;
    return std::clamp<size_t>(std::max(cfg_.max_queue_frames, by_delay), 16, 96);
}

void VideoPlayoutBuffer::set_idr_request_callback(std::function<void()> cb) {
    std::lock_guard<std::mutex> lk(mu_);
    on_idr_req_ = std::move(cb);
}

void VideoPlayoutBuffer::set_external_sync_offset_us(int64_t offset_us, bool valid) {
    std::lock_guard<std::mutex> lk(mu_);
    ext_sync_offset_us_ = offset_us;
    has_ext_sync_offset_ = valid;
}

void VideoPlayoutBuffer::set_group_horizon_us(uint64_t horizon_us) {
    std::lock_guard<std::mutex> lk(mu_);
    group_horizon_us_ = std::min<uint64_t>(horizon_us, 250'000ull);
}

void VideoPlayoutBuffer::reset() {
    std::lock_guard<std::mutex> lk(mu_);
    queue_.clear();
    held_frame_.reset();
    has_held_ = false;
    clock_init_ = false;
    has_media_ts_ = false;
    last_raw_ts32_ = 0;
    unwrapped_media_us_ = 0;
    clock_offset_us_ = 0;
    offset_win_start_us_ = 0;
    cur_win_min_offset_us_ = 0;
    prev_win_min_offset_us_ = 0;
    has_cur_win_min_ = false;
    has_prev_win_min_ = false;
    consecutive_late_ = 0;
    last_arrival_us_ = 0;
    jitter_us_ = 0.0;
    effective_delay_ms_ = double(cfg_.target_delay_ms);
    last_spike_us_ = 0;
    last_decay_us_ = 0;
    awaiting_idr_ = false;
    if (pool_) pool_->clear();
}

uint64_t VideoPlayoutBuffer::unwrap_media_ts_locked(uint32_t raw_ts_us32, uint64_t arrival_us, bool& reanchored) {
    reanchored = false;
    if (!clock_init_) {
        clock_init_ = true;
        has_media_ts_ = (raw_ts_us32 != 0);
        last_raw_ts32_ = raw_ts_us32;
        unwrapped_media_us_ = has_media_ts_ ? uint64_t(raw_ts_us32) : arrival_us;
        clock_offset_us_ = int64_t(arrival_us) - int64_t(unwrapped_media_us_);
        last_arrival_us_ = arrival_us;
        last_decay_us_ = arrival_us;
        reanchored = true;
        return unwrapped_media_us_;
    }

    if (!has_media_ts_) {
        if (raw_ts_us32 != 0) {
            // Sender started stamping media_ts_us after initial unstamped frames: re-anchor cleanly.
            has_media_ts_ = true;
            last_raw_ts32_ = raw_ts_us32;
            unwrapped_media_us_ = uint64_t(raw_ts_us32);
            clock_offset_us_ = int64_t(arrival_us) - int64_t(unwrapped_media_us_);
            last_arrival_us_ = arrival_us;
            reanchored = true;
            return unwrapped_media_us_;
        }
        unwrapped_media_us_ = std::max(unwrapped_media_us_ + 1, arrival_us);
        return unwrapped_media_us_;
    }

    const int32_t delta = int32_t(raw_ts_us32 - last_raw_ts32_);
    // Large discontinuity (> 2 s backwards or forwards) -> sender restarted, re-anchor clock
    if (delta < -2'000'000 || delta > 2'000'000) {
        last_raw_ts32_ = raw_ts_us32;
        unwrapped_media_us_ += 16'667;
        clock_offset_us_ = int64_t(arrival_us) - int64_t(unwrapped_media_us_);
        jitter_us_ = 0.0;
        last_arrival_us_ = arrival_us;
        reanchored = true;
        return unwrapped_media_us_;
    }

    if (delta >= 0) {
        last_raw_ts32_ = raw_ts_us32;
        unwrapped_media_us_ += uint64_t(delta);
        return unwrapped_media_us_;
    }
    // Slight out-of-order timestamp: do NOT move `last_raw_ts32_` backwards so the next in-order frame
    // does not double-count `|delta|` and permanently drift the playout clock forward.
    const uint64_t back = uint64_t(-int64_t(delta));
    return unwrapped_media_us_ >= back ? (unwrapped_media_us_ - back) : 0;
}

void VideoPlayoutBuffer::request_idr_if_due_locked(uint64_t now_us, std::function<void()>& out_cb) {
    const uint64_t limit_us = uint64_t(cfg_.idr_rate_limit_ms) * 1000ull;
    if (last_idr_req_us_ == 0 || now_us - last_idr_req_us_ >= limit_us) {
        last_idr_req_us_ = now_us;
        ++idr_requests_;
        out_cb = on_idr_req_;
    }
}

void VideoPlayoutBuffer::push_frame(Image img, uint32_t frame_id, uint32_t media_ts_us32, uint64_t arrival_us,
                                    bool is_keyframe, bool corrupt_or_incomplete) {
    if (img.width <= 0 || img.height <= 0 || img.data.empty()) return;
    auto img_ptr = pool_ ? pool_->acquire_move(std::move(img)) : std::make_shared<const Image>(std::move(img));
    push_frame_shared(std::move(img_ptr), frame_id, media_ts_us32, arrival_us, is_keyframe, corrupt_or_incomplete);
}

void VideoPlayoutBuffer::push_frame_copy(const Image& src, uint32_t frame_id, uint32_t media_ts_us32,
                                         uint64_t arrival_us, bool is_keyframe, bool corrupt_or_incomplete) {
    if (src.width <= 0 || src.height <= 0 || src.data.empty()) return;
    std::shared_ptr<const Image> img_ptr;
    if (!corrupt_or_incomplete) {
        img_ptr = pool_ ? pool_->acquire_copy(src) : std::make_shared<const Image>(src);
    }
    push_frame_shared(std::move(img_ptr), frame_id, media_ts_us32, arrival_us, is_keyframe, corrupt_or_incomplete);
}

void VideoPlayoutBuffer::push_frame_shared(std::shared_ptr<const Image> img_ptr, uint32_t frame_id,
                                           uint32_t media_ts_us32, uint64_t arrival_us,
                                           bool is_keyframe, bool corrupt_or_incomplete) {
    std::function<void()> idr_cb;
    {
        std::lock_guard<std::mutex> lk(mu_);
        ++frames_pushed_;

        if (corrupt_or_incomplete) {
            ++frames_dropped_corrupt_;
            awaiting_idr_ = true;
            request_idr_if_due_locked(arrival_us, idr_cb);
        } else if (awaiting_idr_) {
            if (is_keyframe) {
                awaiting_idr_ = false;
            } else {
                ++frames_dropped_corrupt_;
                request_idr_if_due_locked(arrival_us, idr_cb);
                goto done;
            }
        }

        if (!corrupt_or_incomplete && img_ptr && img_ptr->width > 0 && img_ptr->height > 0) {
            bool reanchored = false;
            const uint64_t media_ts = unwrap_media_ts_locked(media_ts_us32, arrival_us, reanchored);
            if (reanchored) {
                offset_win_start_us_ = arrival_us;
                cur_win_min_offset_us_ = clock_offset_us_;
                prev_win_min_offset_us_ = clock_offset_us_;
                has_cur_win_min_ = true;
                has_prev_win_min_ = false;
                consecutive_late_ = 0;
            } else {
                const int64_t sample_offset = int64_t(arrival_us) - int64_t(media_ts);

                // Two-bucket 4-second rolling minimum baseline (2 s per bucket):
                // absorbs transient Wi-Fi spikes WITHOUT letting a single ancient fast packet permanently
                // under-estimate baseline RTT and starve a 100 ms static buffer when Wi-Fi load rises!
                constexpr uint64_t kBucketUs = 2'000'000ull;
                if (offset_win_start_us_ == 0) {
                    offset_win_start_us_ = arrival_us;
                    cur_win_min_offset_us_ = sample_offset;
                    has_cur_win_min_ = true;
                } else if (arrival_us >= offset_win_start_us_ + kBucketUs) {
                    prev_win_min_offset_us_ = has_cur_win_min_ ? cur_win_min_offset_us_ : sample_offset;
                    has_prev_win_min_ = true;
                    cur_win_min_offset_us_ = sample_offset;
                    has_cur_win_min_ = true;
                    offset_win_start_us_ = arrival_us;
                } else if (!has_cur_win_min_ || sample_offset < cur_win_min_offset_us_) {
                    cur_win_min_offset_us_ = sample_offset;
                    has_cur_win_min_ = true;
                }
                const int64_t rolling_min =
                    has_prev_win_min_ ? std::min(prev_win_min_offset_us_, cur_win_min_offset_us_)
                                      : cur_win_min_offset_us_;

                const int64_t excess = sample_offset - clock_offset_us_;
                if (excess < 0) {
                    // Faster network path observed: tighten baseline smoothly (25% step, or 50% on
                    // huge >150 ms recovery) so one lucky fast Wi-Fi packet never snaps the playout
                    // clock downward and triggers sawtooth drops/stutter on the next frame!
                    clock_offset_us_ += (excess < -150'000) ? (excess / 2) : (excess / 4);
                } else {
                    const uint64_t dt_us = arrival_us > last_arrival_us_ ? (arrival_us - last_arrival_us_) : 0;
                    // Gentle upward slew toward rolling minimum baseline (up to 4 ms/s when rolling_min shifted up,
                    // <= 1500 ppm otherwise so 59.94 vs 60.00 fps (1001 ppm) & quartz drift track cleanly).
                    if (rolling_min > clock_offset_us_) {
                        const int64_t shift = rolling_min - clock_offset_us_;
                        const int64_t max_slew = std::max<int64_t>(1, int64_t(dt_us / 250));  // 4 ms/s
                        clock_offset_us_ += std::min(shift, max_slew);
                    } else {
                        const int64_t max_drift = std::max<int64_t>(1, int64_t((dt_us * 3) / 2000));  // 1500 ppm
                        clock_offset_us_ += std::min<int64_t>(excess, max_drift);
                    }

                    // Inter-arrival jitter EMA
                    jitter_us_ = jitter_us_ * 0.875 + double(excess) * 0.125;
                }
                // Gently blend Min-RTT/2 sync_offset_us when available (bounded <= 1500 ppm slew).
                if (has_ext_sync_offset_) {
                    const int64_t minrtt_target = -ext_sync_offset_us_;
                    const int64_t delta = minrtt_target - clock_offset_us_;
                    if (std::abs(delta) < 250'000) {
                        const uint64_t dt_us = arrival_us > last_arrival_us_ ? (arrival_us - last_arrival_us_) : 16'667;
                        const int64_t cap = std::max<int64_t>(1, int64_t((dt_us * 3) / 2000));  // 1500 ppm
                        clock_offset_us_ += std::clamp(delta, -cap, cap);
                    }
                }
            }
            last_arrival_us_ = arrival_us;

            if (cfg_.fixed_delay_mode) {
                effective_delay_ms_ = double(cfg_.target_delay_ms);
            } else {
                const double jitter_ms = jitter_us_ / 1000.0;
                const double desired = std::clamp(std::max(double(cfg_.target_delay_ms), jitter_ms * 3.0 + 8.0),
                                                  double(cfg_.target_delay_ms), double(cfg_.adaptive_max_ms));
                if (desired > effective_delay_ms_) {
                    effective_delay_ms_ = desired;
                    last_spike_us_ = arrival_us;
                } else if (arrival_us > last_spike_us_ + 2'000'000ull && arrival_us > last_decay_us_) {
                    const double dt_s = double(arrival_us - last_decay_us_) / 1e6;
                    effective_delay_ms_ = std::max(double(cfg_.target_delay_ms), effective_delay_ms_ - dt_s * 4.0);
                }
                last_decay_us_ = arrival_us;
            }

            const int64_t base_delay_us = int64_t(std::llround(effective_delay_ms_ * 1000.0));
            const int64_t delay_us = (group_horizon_us_ > 0ull)
                                         ? std::max<int64_t>(base_delay_us, int64_t(group_horizon_us_))
                                         : base_delay_us;
            int64_t scheduled_base = int64_t(media_ts) + clock_offset_us_;
            int64_t due_signed = scheduled_base + delay_us;

            // Sustained lateness self-healing: if 5+ consecutive frames arrive AFTER their playout deadline
            // (baseline RTT jumped above target delay), nudge clock_offset_us_ smoothly so buffer refills
            // cleanly instead of starving at 0 ms and stuttering!
            if (due_signed + 5'000 < int64_t(arrival_us)) {
                ++consecutive_late_;
                if (consecutive_late_ >= 5) {
                    const int64_t lateness = int64_t(arrival_us) - due_signed;
                    clock_offset_us_ += std::max<int64_t>(2000, lateness / 4);
                    scheduled_base = int64_t(media_ts) + clock_offset_us_;
                    due_signed = scheduled_base + delay_us;
                }
            } else {
                consecutive_late_ = 0;
            }
            const uint64_t due_us = uint64_t(std::max<int64_t>(0, due_signed));

            QueuedFrame qf;
            qf.image = std::move(img_ptr);
            qf.frame_id = frame_id;
            qf.media_ts_us = media_ts;
            qf.due_us = due_us;
            qf.is_keyframe = is_keyframe;

            // Insert keeping monotonic media_ts order
            auto it = queue_.end();
            while (it != queue_.begin()) {
                auto prev = std::prev(it);
                if (prev->media_ts_us <= qf.media_ts_us) break;
                it = prev;
            }
            queue_.insert(it, std::move(qf));

            const size_t max_q = effective_max_queue_locked();
            while (queue_.size() > max_q) {
                queue_.pop_front();
                ++frames_dropped_late_;
            }
        }
    }

done:
    if (idr_cb) idr_cb();
}

bool VideoPlayoutBuffer::advance_locked(uint64_t now_us) {
    // Hold threshold 45 ms: avoids falsely counting normal 30 fps (33.3 ms) intervals as frame holds.
    constexpr uint64_t kFrameHoldThresholdUs = 45'000ull;
    if (queue_.empty()) {
        if (has_held_ && last_advance_us_ != 0 && now_us > last_advance_us_ + kFrameHoldThresholdUs) {
            ++frames_held_;
            last_advance_us_ = now_us;
        }
        return false;
    }

    int released = 0;
    QueuedFrame latest_due;
    while (!queue_.empty() && queue_.front().due_us <= now_us) {
        if (released > 0) ++frames_dropped_late_;
        latest_due = std::move(queue_.front());
        queue_.pop_front();
        ++released;
    }

    if (released > 0) {
        held_frame_ = std::move(latest_due.image);
        has_held_ = (held_frame_ != nullptr && held_frame_->width > 0);
        ++held_seq_;
        ++frames_released_;
        last_advance_us_ = now_us;
        return true;
    }

    if (has_held_ && last_advance_us_ != 0 && now_us > last_advance_us_ + kFrameHoldThresholdUs) {
        ++frames_held_;
        last_advance_us_ = now_us;
    }
    return false;
}

bool VideoPlayoutBuffer::advance(uint64_t now_us) {
    std::lock_guard<std::mutex> lk(mu_);
    return advance_locked(now_us);
}

bool VideoPlayoutBuffer::copy_held_frame(Image& out, uint64_t& inout_seq) const {
    std::lock_guard<std::mutex> lk(mu_);
    if (!has_held_ || !held_frame_ || held_seq_ == inout_seq || held_frame_->width <= 0) return false;
    out = *held_frame_;
    inout_seq = held_seq_;
    return true;
}

bool VideoPlayoutBuffer::poll_frame(uint64_t now_us, Image& out, uint64_t& inout_seq) {
    std::lock_guard<std::mutex> lk(mu_);
    advance_locked(now_us);
    if (!has_held_ || !held_frame_ || held_seq_ == inout_seq || held_frame_->width <= 0) return false;
    out = *held_frame_;
    inout_seq = held_seq_;
    return true;
}

bool VideoPlayoutBuffer::poll_frame_shared(uint64_t now_us, std::shared_ptr<const Image>& out, uint64_t& inout_seq) {
    std::lock_guard<std::mutex> lk(mu_);
    advance_locked(now_us);
    if (!has_held_ || !held_frame_ || held_seq_ == inout_seq || held_frame_->width <= 0) return false;
    out = held_frame_;
    inout_seq = held_seq_;
    return true;
}

VideoPlayoutStats VideoPlayoutBuffer::stats() const {
    std::lock_guard<std::mutex> lk(mu_);
    VideoPlayoutStats s{};
    s.target_delay_ms = cfg_.target_delay_ms;
    s.effective_delay_ms = effective_delay_ms_;
    s.fixed_mode = cfg_.fixed_delay_mode;
    s.jitter_ms = jitter_us_ / 1000.0;
    s.queued_frames = uint32_t(queue_.size());
    s.frames_pushed = frames_pushed_;
    s.frames_released = frames_released_;
    s.frames_held = frames_held_;
    s.frames_dropped_late = frames_dropped_late_;
    s.frames_dropped_corrupt = frames_dropped_corrupt_;
    s.idr_requests = idr_requests_;
    return s;
}

}  // namespace lv
