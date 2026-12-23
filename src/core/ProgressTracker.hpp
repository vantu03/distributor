// SPDX-License-Identifier: MIT
// Single source of truth for update download/verify/extract lifecycle progress,
// monotonic throttling, smoothed download rate (excluding resumed bytes), and ETA.
#pragma once

#include "foundation/Http.hpp"

#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstdint>
#include <deque>
#include <functional>

namespace distributor::core {

enum class ProgressStage : std::int32_t {
    downloading = 0,
    verifying = 1,
    applying_delta = 2,
    falling_back_to_full = 3,
    extracting = 4,
    completed = 5,
    paused = 6,
};

struct UpdateProgress {
    ProgressStage stage = ProgressStage::downloading;
    bool using_delta = false;
    std::uint64_t received_bytes = 0;
    std::uint64_t total_bytes = 0;
    std::uint64_t resumed_bytes = 0;
    std::uint64_t elapsed_ms = 0;
    double bytes_per_second = 0.0;
    double remaining_seconds = -1.0;  // < 0 when unavailable (unknown total / insufficient samples / non-download stage)
};

using UpdateProgressFn = std::function<void(const UpdateProgress&)>;

// Tracks a single update operation from start to completion.
// Throttles intermediate updates using a monotonic clock (~100 ms default) while
// guaranteeing immediate emission on operation start, stage transitions, Range
// restarts/retries, Content-Length discovery, stage end, and completion.
class ProgressTracker {
public:
    using Clock = std::chrono::steady_clock;
    using TimePoint = Clock::time_point;
    using Milliseconds = std::chrono::milliseconds;

    static constexpr Milliseconds kDefaultThrottleInterval{100};
    static constexpr Milliseconds kSpeedWindow{2000};
    static constexpr Milliseconds kSampleBucket{50};
    static constexpr double kMinSpeedWindowSeconds = 0.10;
    static constexpr double kMinEtaWindowSeconds = 0.20;
    static constexpr Milliseconds kStallZeroTimeout{2000};

    explicit ProgressTracker(UpdateProgressFn callback,
                             Milliseconds throttle_interval = kDefaultThrottleInterval,
                             TimePoint start_time = Clock::now())
        : callback_(std::move(callback)),
          throttle_interval_(throttle_interval),
          start_time_(start_time),
          last_emit_time_(start_time) {}

    void set_using_delta(bool using_delta) noexcept { using_delta_ = using_delta; }

    void on_transfer(const net::TransferEvent& ev, TimePoint now = Clock::now()) {
        if (is_paused_) {
            resume(now);
        }
        const bool stage_changed = !has_emitted_ || stage_ != ProgressStage::downloading;
        stage_ = ProgressStage::downloading;

        if (ev.reset) {
            reset_speed_estimator();
            emitted_stage_end_ = false;
            resumed_bytes_ = ev.resumed_bytes;
            received_bytes_ = ev.received_bytes;
            total_bytes_ = ev.total_bytes;
            if (ev.newly_received > 0) {
                record_wire_bytes(ev.newly_received, now);
            }
            update_eta(ev.finished, now);
            emit(now, true);
            return;
        }

        const bool total_discovered = (total_bytes_ == 0 && ev.total_bytes > 0);
        resumed_bytes_ = ev.resumed_bytes;
        received_bytes_ = ev.received_bytes;
        if (ev.total_bytes > 0) {
            total_bytes_ = ev.total_bytes;
        }

        if (ev.newly_received > 0) {
            record_wire_bytes(ev.newly_received, now);
        } else if (!ev.finished && has_wire_byte_) {
            decay_speed_on_stall(now);
        }

        update_eta(ev.finished, now);

        const bool stage_reached_end =
            (total_bytes_ > 0 && received_bytes_ >= total_bytes_ && !emitted_stage_end_);
        const bool force = stage_changed || total_discovered || ev.finished || stage_reached_end;
        emit(now, force);
    }

    void pause(std::uint64_t received_bytes, std::uint64_t known_total, TimePoint now = Clock::now()) {
        if (!is_paused_) {
            is_paused_ = true;
            pause_started_ = now;
        }
        stage_ = ProgressStage::paused;
        received_bytes_ = received_bytes;
        if (known_total > 0) {
            total_bytes_ = known_total;
        }
        reset_speed_estimator();
        emitted_stage_end_ = false;
        emit(now, true);
    }

    void resume(TimePoint now = Clock::now()) {
        if (is_paused_) {
            if (now > pause_started_) {
                paused_accumulated_ += std::chrono::duration_cast<Milliseconds>(now - pause_started_);
            }
            is_paused_ = false;
        }
        reset_speed_estimator();
    }

    void begin_stage(ProgressStage stage, bool using_delta, std::uint64_t total_bytes,
                     TimePoint now = Clock::now()) {
        if (is_paused_) resume(now);
        stage_ = stage;
        using_delta_ = using_delta;
        received_bytes_ = 0;
        total_bytes_ = total_bytes;
        if (stage == ProgressStage::falling_back_to_full) {
            resumed_bytes_ = 0;
        }
        reset_speed_estimator();
        emitted_stage_end_ = false;
        emit(now, true);
    }

    void update_stage(std::uint64_t done, std::uint64_t total, TimePoint now = Clock::now()) {
        received_bytes_ = done;
        if (total > 0 || total_bytes_ == 0) {
            total_bytes_ = total;
        }
        const bool stage_reached_end =
            (total_bytes_ > 0 && received_bytes_ >= total_bytes_ && !emitted_stage_end_);
        emit(now, stage_reached_end);
    }

    void complete(bool using_delta, std::uint64_t final_bytes, TimePoint now = Clock::now()) {
        stage_ = ProgressStage::completed;
        using_delta_ = using_delta;
        received_bytes_ = final_bytes;
        total_bytes_ = final_bytes;
        reset_speed_estimator();
        emit(now, true);
    }

    [[nodiscard]] std::uint64_t emitted_count() const noexcept { return emitted_count_; }
    [[nodiscard]] const UpdateProgress& last_emitted() const noexcept { return last_emitted_; }

private:
    struct Sample {
        TimePoint time;
        std::uint64_t session_bytes = 0;
    };

    void reset_speed_estimator() noexcept {
        samples_.clear();
        session_bytes_ = 0;
        has_wire_byte_ = false;
        bytes_per_second_ = 0.0;
        remaining_seconds_ = -1.0;
    }

    void record_wire_bytes(std::uint64_t newly_received, TimePoint now) {
        session_bytes_ += newly_received;
        last_wire_byte_time_ = now;
        has_wire_byte_ = true;

        if (samples_.empty()) {
            samples_.push_back(Sample{now, session_bytes_});
            bytes_per_second_ = 0.0;
            return;
        }
        if (now >= samples_.back().time && (now - samples_.back().time) >= kSampleBucket) {
            samples_.push_back(Sample{now, session_bytes_});
        }
        trim_old_samples(now);
        recompute_rate(now);
    }

    void decay_speed_on_stall(TimePoint now) {
        if (now <= last_wire_byte_time_) return;
        const auto idle = now - last_wire_byte_time_;
        if (idle >= kStallZeroTimeout) {
            samples_.clear();
            bytes_per_second_ = 0.0;
            return;
        }
        if (!samples_.empty()) {
            trim_old_samples(now);
            recompute_rate(now);
        }
    }

    void trim_old_samples(TimePoint now) {
        while (samples_.size() > 1 && now >= samples_[1].time && (now - samples_[1].time) >= kSpeedWindow) {
            samples_.pop_front();
        }
    }

    void recompute_rate(TimePoint now) noexcept {
        if (samples_.empty() || now <= samples_.front().time) {
            bytes_per_second_ = 0.0;
            return;
        }
        const double span = std::chrono::duration<double>(now - samples_.front().time).count();
        const std::uint64_t delta_bytes =
            session_bytes_ >= samples_.front().session_bytes ? (session_bytes_ - samples_.front().session_bytes) : 0;
        if (span >= kMinSpeedWindowSeconds && delta_bytes > 0) {
            const double rate = static_cast<double>(delta_bytes) / span;
            bytes_per_second_ = std::isfinite(rate) && rate > 0.0 ? rate : 0.0;
        } else {
            bytes_per_second_ = 0.0;
        }
    }

    void update_eta(bool transfer_finished, TimePoint now) noexcept {
        if (stage_ != ProgressStage::downloading || total_bytes_ == 0) {
            remaining_seconds_ = -1.0;
            return;
        }
        if (received_bytes_ >= total_bytes_) {
            remaining_seconds_ = (has_wire_byte_ || transfer_finished) ? 0.0 : -1.0;
            return;
        }
        if (bytes_per_second_ <= 0.0 || samples_.empty() || now <= samples_.front().time) {
            remaining_seconds_ = -1.0;
            return;
        }
        const double span = std::chrono::duration<double>(now - samples_.front().time).count();
        if (span < kMinEtaWindowSeconds) {
            remaining_seconds_ = -1.0;
            return;
        }
        const double eta = static_cast<double>(total_bytes_ - received_bytes_) / bytes_per_second_;
        remaining_seconds_ = (std::isfinite(eta) && eta >= 0.0) ? eta : -1.0;
    }

    void emit(TimePoint now, bool force) {
        if (!force && has_emitted_ && throttle_interval_.count() > 0) {
            if (now >= last_emit_time_ && (now - last_emit_time_) < throttle_interval_) {
                return;
            }
        }
        UpdateProgress snap;
        snap.stage = stage_;
        snap.using_delta = using_delta_;
        snap.received_bytes = received_bytes_;
        snap.total_bytes = total_bytes_;
        snap.resumed_bytes = resumed_bytes_;
        const auto raw_elapsed = now >= start_time_
                                     ? std::chrono::duration_cast<Milliseconds>(now - start_time_)
                                     : Milliseconds{0};
        Milliseconds paused_total = paused_accumulated_;
        if (is_paused_ && now > pause_started_) {
            paused_total += std::chrono::duration_cast<Milliseconds>(now - pause_started_);
        }
        const auto active_elapsed = raw_elapsed > paused_total ? (raw_elapsed - paused_total) : Milliseconds{0};
        snap.elapsed_ms = static_cast<std::uint64_t>(active_elapsed.count());
        snap.bytes_per_second = bytes_per_second_;
        snap.remaining_seconds = remaining_seconds_;

        has_emitted_ = true;
        last_emit_time_ = now;
        last_emitted_ = snap;
        if (total_bytes_ > 0 && received_bytes_ >= total_bytes_) {
            emitted_stage_end_ = true;
        }
        ++emitted_count_;
        if (callback_) {
            callback_(snap);
        }
    }

    UpdateProgressFn callback_;
    Milliseconds throttle_interval_;
    TimePoint start_time_;
    TimePoint last_emit_time_;
    TimePoint last_wire_byte_time_{};
    TimePoint pause_started_{};
    Milliseconds paused_accumulated_{0};
    bool is_paused_ = false;

    ProgressStage stage_ = ProgressStage::downloading;
    bool using_delta_ = false;
    std::uint64_t received_bytes_ = 0;
    std::uint64_t total_bytes_ = 0;
    std::uint64_t resumed_bytes_ = 0;
    std::uint64_t session_bytes_ = 0;
    double bytes_per_second_ = 0.0;
    double remaining_seconds_ = -1.0;

    bool has_emitted_ = false;
    bool has_wire_byte_ = false;
    bool emitted_stage_end_ = false;
    std::uint64_t emitted_count_ = 0;
    UpdateProgress last_emitted_{};
    std::deque<Sample> samples_;
};

}  // namespace distributor::core
