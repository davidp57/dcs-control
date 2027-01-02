// What the app's key block (dcsvr_head_keys.h) says since the last look, and what that means for the view.
#pragma once

#include <array>
#include <atomic>
#include <cstdint>

#include "dcsvr_head_keys.h"
#include "head_view_state.hpp"

namespace head_view {

struct Keys {
    std::array<std::uint32_t, dcsvr_head_keys::kActions> presses{};  // new ones
    std::array<bool, dcsvr_head_keys::kActions> held{};
};

class KeyReader {
public:
    // `ms` is any clock that does not go back.
    Keys read(const volatile dcsvr_head_keys::Block& block, std::uint64_t ms) {
        using namespace dcsvr_head_keys;
        Keys keys;
        const bool written = block.magic == kMagic && block.version == kVersion && block.size >= sizeof(Block);
        // The magic comes last in writing, so first in reading.
        std::atomic_thread_fence(std::memory_order_acquire);
        if (!written) {
            known_ = false;
            return keys;
        }
        const std::uint32_t generation = block.generation, beat = block.beat;
        bool fresh = !known_ || generation != generation_;
        std::array<std::uint32_t, kActions> counts{}, down{};
        for (std::uint32_t i = 0; i < kActions; ++i) {
            counts[i] = block.presses[i];
            down[i] = block.held[i];
            // A count never goes back: then another app is taking the block over at this very moment.
            if (known_ && counts[i] - presses_[i] > 0x7FFFFFFFu) fresh = true;
        }
        std::atomic_thread_fence(std::memory_order_acquire);
        if (block.magic != kMagic || block.generation != generation) {
            known_ = false;
            return keys;
        }
        if (fresh || beat != beat_) beat_ms_ = ms;
        // A block that was there before this reader can be one its app left: held counts once the beat has moved.
        if (fresh) beats_ = false;
        else if (beat != beat_) beats_ = true;
        known_ = true;
        generation_ = generation;
        beat_ = beat;
        const bool alive = beats_ && ms - beat_ms_ <= kBeatTimeoutMs;
        for (std::uint32_t i = 0; i < kActions; ++i) {
            if (!fresh) keys.presses[i] = counts[i] - presses_[i];
            presses_[i] = counts[i];
            keys.held[i] = alive && down[i] != 0;
        }
        return keys;
    }

private:
    bool known_{}, beats_{};
    std::uint32_t generation_{}, beat_{};
    std::uint64_t beat_ms_{};
    std::array<std::uint32_t, dcsvr_head_keys::kActions> presses_{};
};

// One look at the keys, applied to what the pilot wants. `held` is what was held at the look before.
inline void apply_keys(Wanted& wanted, const Keys& keys, std::array<bool, kSnapViews>& held, const Views& views) {
    using namespace dcsvr_head_keys;
    if (views.pivot.enabled && keys.presses[action::pivot] % 2) wanted.pivot = !wanted.pivot;
    // Held, it is the other way round: on when it was off, and off for a moment when it is on. The same while the other key switches it.
    const bool hold = views.pivot.enabled && keys.held[action::pivot_hold];
    if (views.pivot.enabled && hold != wanted.pivot_held) wanted.pivot = !wanted.pivot;
    wanted.pivot_held = hold;
    // With nothing on there is no view to set it for, and it must not come up later.
    if (views.any() && keys.presses[action::set_origin]) { wanted.origin = true; ++wanted.origin_asked; }
    if (views.any() && keys.presses[action::release_origin]) { wanted.origin = false; ++wanted.origin_asked; }
    const auto show = [&](int view) { wanted.snap = view; ++wanted.snap_asked; };
    for (int i = 0; i < kSnapViews; ++i) {
        const auto index = static_cast<std::size_t>(i);
        const SnapView& view = views.snaps[index];
        const bool now = keys.held[action::snap_view_1 + index], before = held[index];
        held[index] = now;
        if (!view.defined || view.hold) {
            // Another view takes over; the one held before it does not come back when that one goes.
            if (view.defined && now && !before) show(i);
            if (wanted.snap == i && !(view.defined && now)) wanted.snap = -1;
        } else if (keys.presses[action::snap_view_1 + index] % 2) {
            if (wanted.snap == i) wanted.snap = -1;
            else show(i);
        }
    }
}

}  // namespace head_view
