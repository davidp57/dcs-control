// One filtered head per display time, whoever asks, in whatever order (MIT parts: LICENSE-dcs-hmd-smoothing.txt).
//
// Frame generation above this layer asks for several display times per image: the image's own, the generated ones after
// it, and the present. So a display time may be asked twice, or after a later one. Every answer is kept for a while with
// the filter's state behind it: a time asked again gets the same head, and a new time continues from the newest answer
// before it. A time older than the latest answer therefore never moves the later ones. Not thread-safe: the layer locks.
#pragma once

#include <array>
#include <cstddef>
#include <cstdint>
#include <limits>

#include "one_euro.hpp"

namespace head_smoothing {

class HeadFilter {
public:
    // Without a sample for this long (a menu, a load, a headset taken off) the filter starts over.
    static constexpr std::int64_t kMaxGapNs = 250'000'000;
    // Some seconds' worth would do no harm; this covers the frames in flight with many questions per frame.
    static constexpr std::size_t kKept = 256;

    // The head already answered for this display time, or null.
    const Pose* find(std::int64_t time) const {
        for (std::size_t i = 0; i < used_; ++i)
            if (answers_[i].time == time) return &answers_[i].state.filtered;
        return nullptr;
    }

    // The filtered head for a display time, from the head the runtime gives for it. A time already answered keeps its answer.
    Pose locate(std::int64_t time, const Pose& raw, const Tuning& tuning) {
        if (const Pose* known = find(time)) return *known;
        const Answer* from = nullptr;
        for (std::size_t i = 0; i < used_; ++i) {
            const Answer& a = answers_[i];
            if (a.time < time && (!from || a.time > from->time)) from = &a;
        }
        // Across the moment of a restart nothing is continued: from before it to after it.
        if (from && from->time < restart_ && time >= restart_) from = nullptr;
        if (from && time - from->time > kMaxGapNs) from = nullptr;
        if (from && jumped(from->state, raw)) {
            from = nullptr;
            ++jumps_;
        }
        if (!from) ++starts_;
        const FilterState state = from ? step(from->state, raw, static_cast<float>(static_cast<double>(time - from->time) * 1e-9), tuning)
                                       : start(raw);
        answers_[next_] = {time, state};
        next_ = (next_ + 1) % kKept;
        used_ = used_ < kKept ? used_ + 1 : used_;
        return state.filtered;
    }

    // A recentre takes effect at this display time: from it on the head starts over, and the answers already given for
    // later times, made in the old world, go.
    void restart_at(std::int64_t time) {
        std::size_t kept = 0;
        // next_ is where the oldest answer is once the ring is full: the kept ones stay in the order they came.
        const std::size_t first = used_ < kKept ? 0 : next_;
        std::array<Answer, kKept> old = answers_;
        for (std::size_t i = 0; i < used_; ++i) {
            const Answer& a = old[(first + i) % kKept];
            if (a.time < time) answers_[kept++] = a;
        }
        used_ = kept;
        next_ = kept % kKept;
        restart_ = time;
    }

    // The runtime had no head at this display time: what comes after it continues nothing from before it.
    void lost_at(std::int64_t time) { restart_ = std::max(restart_, time); }

    void clear() {
        used_ = next_ = 0;
        restart_ = std::numeric_limits<std::int64_t>::min();
    }
    bool empty() const { return used_ == 0; }
    std::uint64_t starts() const { return starts_; }  // every start, the jumps among them
    std::uint64_t jumps() const { return jumps_; }

private:
    struct Answer {
        std::int64_t time{};
        FilterState state;
    };
    std::array<Answer, kKept> answers_{};
    std::size_t used_{}, next_{};
    std::int64_t restart_{std::numeric_limits<std::int64_t>::min()};
    std::uint64_t starts_{}, jumps_{};
};

}  // namespace head_smoothing
