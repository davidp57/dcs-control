// This Source Code Form is subject to the terms of the Mozilla Public License, v. 2.0. If a copy of the MPL was not
// distributed with this file (LICENSE-VectorXR.txt beside it), You can obtain one at https://mozilla.org/MPL/2.0/.
//
// How the turned head goes from one display time to the next. The rules are those of VectorXR's Pivot and Snap Views, by
// DienerTech LLC (vectorxr_pivot.hpp says where from); the state is DCS Control's: one plain value, which the layer keeps
// for each display time, so a time asked twice gets the same head and an older time never moves a newer one.
//
// The turned head is the real one turned about the anchor (where the pilot sits) and moved:
//   offset = ease (a snap view, or what is left of one on its way out) + the pivot's motion
// Every switch keeps the head where it was shown and lets `ease` go from there (rebase), so nothing ever jumps.
#pragma once

#include <array>
#include <cstdint>
#include <optional>

#include "vectorxr_pivot.hpp"

namespace head_view {

constexpr int kSnapViews = 16;
constexpr double kAnchorSeconds = 5;
constexpr double kSteepPitch = 80 * kDegree;  // above it the way a head faces says little

struct SnapView {
    bool defined{};
    Offset offset;  // OpenXR's signs, radians and metres
    double seconds{0.18};
    bool hold{};
};
struct PivotSettings {
    bool enabled{}, active_at_start{};
    Axis yaw, pitch;
    double ramp_seconds{0.35}, smoothing{0.2};
    bool apply_to_snap_views{};
};
struct Views {
    PivotSettings pivot;
    std::array<SnapView, kSnapViews> snaps;
    bool any() const {
        if (pivot.enabled) return true;
        for (const SnapView& s : snaps)
            if (s.defined) return true;
        return false;
    }
};

// What the pilot wants now. The counters say that something was asked again, though its value is the same.
struct Wanted {
    bool pivot{};
    bool pivot_held{};  // its held key is down, and has switched it
    int snap{-1};
    unsigned snap_asked{}, origin_asked{};
    bool origin{};  // set (true) or released
};

// A recentre: from `time` on the space's numbers mean other places. `count` tells it from the one before.
struct Recentre { unsigned count{}; std::int64_t time{}; };

struct HeadState {
    Transition ease;
    double motion_yaw{}, motion_pitch{}, gain{};
    // How far the head is turned from what the pivot counts from. Followed from one time to the next, not measured anew:
    // behind the pilot the angle would go from +180 to -180, and straight up it can be anything.
    std::optional<double> turn;
    int snap{-1};
    SnapView snap_taken;  // as it was when the ease was last aimed at it
    unsigned snap_asked{}, origin_asked{}, recentres{};
    // With "apply to snap views": the head the motion is measured from while a snap view is on.
    bool stacked{};
    double stack_yaw{}, stack_pitch{};
    std::optional<Vec3> anchor;
    struct Origin { double yaw{}, pitch{}; Quat q; };
    std::optional<Origin> origin;
    // The head of the time before, for a recentre the runtime does not tell.
    std::optional<Vec3> last_place;
    bool silent_recentre{};  // found in this step

    bool idle() const { return snap < 0 && gain <= 0 && !ease.active && nearly_equal(ease.current, {}); }
    bool adds() const;  // the turned head is another one than the real
    // Nothing has to be known of the head to go on from here.
    bool asleep(const Wanted& wanted) const {
        return idle() && !wanted.pivot && wanted.snap < 0 && wanted.snap_asked == snap_asked && wanted.origin_asked == origin_asked && !origin;
    }
};

namespace detail {

inline bool motion_shown(const HeadState& s) { return s.snap < 0 || s.stacked; }
inline Offset motion_of(const HeadState& s) {
    const double gain = smooth_step(s.gain);
    const double yaw = std::clamp(s.motion_yaw * gain, -kPi, kPi);
    return {yaw, std::clamp(s.motion_pitch * gain, -kMaxPitchOffset, kMaxPitchOffset), 0, 0, 0};
}
inline Offset shown_motion(const HeadState& s) { return motion_shown(s) ? motion_of(s) : Offset{}; }
// A snap view's place is given in the axes of the origin.
inline Quat snap_axes(const HeadState& s) { return s.origin ? s.origin->q : Quat{}; }

}  // namespace detail

inline bool HeadState::adds() const { return !nearly_equal(ease.current + detail::shown_motion(*this), {}); }

// The turned head of a real one.
inline Pose turned_head(const HeadState& s, const Pose& head) {
    Offset o = s.ease.current + detail::shown_motion(s);
    // Past straight up the view would come out upside down.
    constexpr double most = 89 * kDegree;
    const double pitch = pitch_of(head.q);
    // Two named limits: with them inside the call the optimized MSVC build (v145) read a wild address once one was reached.
    const double down = std::min(0.0, -most - pitch), up = std::max(0.0, most - pitch);
    o.pitch = std::clamp(o.pitch, down, up);
    const Quat extra = extra_rotation(yaw_of(head.q), o.yaw, o.pitch);
    // The whole way of the head from the anchor turns with the view: leaning forward goes where the pilot looks.
    const Vec3 anchor = s.anchor.value_or(head.p);
    return {normalized(extra * head.q), anchor + rotate(extra, head.p - anchor) + rotate(detail::snap_axes(s), translation_of(o))};
}

namespace detail {

// Changes the state and leaves the turned head where it was: the difference goes into the ease, which then goes to
// `target` in `seconds`.
template <class Change> void rebase(HeadState& s, const Pose& head, const Offset& target, double seconds, Change&& change) {
    const Pose before = turned_head(s, head);
    change(s);
    const Offset motion = shown_motion(s);
    Offset keep{wrapped(yaw_of(before.q) - yaw_of(head.q) - motion.yaw), pitch_of(before.q) - pitch_of(head.q) - motion.pitch, 0, 0, 0};
    const Quat extra = extra_rotation(yaw_of(head.q), keep.yaw + motion.yaw, keep.pitch + motion.pitch);
    const Vec3 anchor = s.anchor.value_or(head.p);
    const Vec3 moved = rotate(conjugate(snap_axes(s)), before.p - anchor - rotate(extra, head.p - anchor));
    keep.right = moved.x;
    keep.up = moved.y;
    keep.forward = -moved.z;
    // Nothing to carry over and the same target: a transition under way is left alone.
    if (nearly_equal({wrapped(keep.yaw - s.ease.current.yaw), keep.pitch - s.ease.current.pitch, keep.right - s.ease.current.right,
            keep.up - s.ease.current.up, keep.forward - s.ease.current.forward}, {}) && nearly_equal(target, s.ease.target)) return;
    s.ease.current = keep;
    s.ease.retarget(target, seconds);
}

inline double head_yaw(const HeadState& s, const Pose& head) { return wrapped(yaw_of(head.q) - (s.origin ? s.origin->yaw : 0.0)); }
inline double head_pitch(const HeadState& s, const Pose& head) { return pitch_of(head.q) - (s.origin ? s.origin->pitch : 0.0); }

inline void measure_from_here(HeadState& s, const Pose& head) {
    s.stacked = true;
    s.stack_yaw = yaw_of(head.q);
    s.stack_pitch = pitch_of(head.q);
    s.motion_yaw = s.motion_pitch = 0;
    s.turn = 0;
}
inline double measured_turn(const HeadState& s, const Pose& head) { return s.stacked ? wrapped(yaw_of(head.q) - s.stack_yaw) : head_yaw(s, head); }
// What the pivot adds to this head once its smoothing has caught up.
inline void motion_target(const HeadState& s, const Views& v, const Pose& head, double& yaw, double& pitch) {
    yaw = s.turn.value_or(0);
    pitch = s.stacked ? pitch_of(head.q) - s.stack_pitch : head_pitch(s, head);
    yaw = std::clamp(continuous_extra(yaw, v.pivot.yaw), -kPi, kPi);
    pitch = std::clamp(continuous_extra(pitch, v.pivot.pitch), -kMaxPitchOffset, kMaxPitchOffset);
}
inline void end_stack(HeadState& s, const Views& v, const Wanted& wanted, const Pose& head) {
    s.stacked = false;
    s.turn = measured_turn(s, head);
    if (wanted.pivot) motion_target(s, v, head, s.motion_yaw, s.motion_pitch);
}
// Follows the head's turn. Where it cannot be followed (past 270 degrees the other way round is meant; after a look
// straight up the head can face anywhere) the pivot starts from the new turn and the view eases there.
inline void follow_turn(HeadState& s, const Views& v, const Pose& head) {
    if (s.turn && std::abs(pitch_of(head.q)) > kSteepPitch) return;
    const double measured = measured_turn(s, head);
    const double step = s.turn ? wrapped(measured - *s.turn) : 0;
    if (!s.turn) s.turn = measured;
    else if (std::abs(step) <= 30 * kDegree && std::abs(*s.turn + step) <= 270 * kDegree) *s.turn += step;
    else rebase(s, head, s.ease.target, std::max({0.35, v.pivot.ramp_seconds, s.ease.remaining()}), [&](HeadState& t) {
        t.turn = measured;
        motion_target(t, v, head, t.motion_yaw, t.motion_pitch);
    });
}

// The runtime gave the same place other numbers: where the head is now is the seat, and ahead is the space's own ahead.
inline void recentred(HeadState& s, const Pose& head, double settle_seconds) {
    if (s.anchor) s.anchor = head.p;
    if (s.origin) {
        s.origin->q = normalized(yaw_rotation(-s.origin->yaw) * s.origin->q);
        s.origin->yaw = 0;
    }
    s.turn.reset();
    if (s.stacked) rebase(s, head, s.ease.target, s.ease.active ? s.ease.remaining() : settle_seconds, [&](HeadState& t) { measure_from_here(t, head); });
}

// Some runtimes recentre without a word. A head does about 2 m/s: more than 10 cm and 3 m/s between two images is not it.
// Under 1 ms is not two images, and after 100 ms (a load) a real head can be anywhere.
inline bool jumped(const HeadState& s, const Pose& head, double seconds) {
    return s.last_place && s.anchor && seconds >= 0.001 && seconds <= 0.1 && length(head.p - *s.last_place) > std::max(0.10, 3.0 * seconds);
}

}  // namespace detail

// The state of a new display time, `seconds` after the one in `s`. `head` is the real head in the layer's LOCAL space;
// `placed` is false while only its rotation is known.
inline void advance(HeadState& s, const Views& v, const Wanted& wanted, const Recentre& recentre, bool runtime_tells, std::int64_t time,
    const Pose& head, bool placed, double seconds) {
    using namespace detail;
    const double settle = v.pivot.ramp_seconds;
    s.silent_recentre = placed && !runtime_tells && jumped(s, head, seconds);
    const bool told = recentre.count != s.recentres && time >= recentre.time;
    if ((told || s.silent_recentre) && placed) recentred(s, head, settle);
    if (told && placed) s.recentres = recentre.count;
    s.last_place = placed ? std::optional(head.p) : std::nullopt;
    seconds = std::clamp(seconds, 0.0, 0.1);  // after a pause the view goes on, it does not arrive at once

    s.ease.advance(seconds);

    // The pivot before the switches, so they start from the motion of this head.
    s.gain = advance_gain(s.gain, wanted.pivot, v.pivot.ramp_seconds, seconds);
    if (wanted.pivot) {
        follow_turn(s, v, head);
        double yaw{}, pitch{};
        motion_target(s, v, head, yaw, pitch);
        const double blend = blend_for(v.pivot.smoothing, seconds);
        s.motion_yaw += (yaw - s.motion_yaw) * blend;
        s.motion_pitch += (pitch - s.motion_pitch) * blend;
    } else if (s.gain <= 0) {
        s.motion_yaw = s.motion_pitch = 0;
        s.stacked = false;
        s.turn.reset();
    }

    if (wanted.origin_asked != s.origin_asked) {
        s.origin_asked = wanted.origin_asked;
        rebase(s, head, s.ease.target, settle, [&](HeadState& t) {
            if (wanted.origin) t.origin = HeadState::Origin{yaw_of(head.q), pitch_of(head.q), head.q};
            else t.origin.reset();
            if (placed) t.anchor = head.p;
            if (!t.stacked) t.turn = measured_turn(t, head);
            if (wanted.pivot && !t.stacked) motion_target(t, v, head, t.motion_yaw, t.motion_pitch);
        });
    }
    if (!s.anchor && placed && (wanted.pivot || wanted.snap >= 0 || s.origin)) s.anchor = head.p;
    // While nothing is added the anchor can move unseen. It goes to the head in some seconds, so a headset that lay on the
    // desk when the pivot came on, or a recentre inside DCS, does not leave the view turning about that place.
    if (s.anchor && placed && !s.origin && nearly_equal(s.ease.current + shown_motion(s), {}, 1e-6)) {
        const double part = 1 - std::exp(-seconds / kAnchorSeconds);
        const Vec3 way = head.p - *s.anchor;
        s.anchor = *s.anchor + Vec3{way.x * part, way.y * part, way.z * part};
    }

    const bool stack = v.pivot.apply_to_snap_views && wanted.pivot;
    const int snap = wanted.snap >= 0 && v.snaps[static_cast<std::size_t>(wanted.snap)].defined ? wanted.snap : -1;
    if (snap >= 0 && (snap != s.snap || wanted.snap_asked != s.snap_asked)) {
        const SnapView& view = v.snaps[static_cast<std::size_t>(snap)];
        // From the head of this moment: afterwards the head is free to look around in the view.
        Offset target = view.offset;
        target.yaw = wrapped(target.yaw - head_yaw(s, head));
        target.pitch = std::clamp(target.pitch - head_pitch(s, head), -kMaxPitchOffset, kMaxPitchOffset);
        rebase(s, head, target, view.seconds, [&](HeadState& t) {
            t.snap = snap;
            t.snap_taken = view;
            if (stack) measure_from_here(t, head);
            else end_stack(t, v, wanted, head);
        });
    } else if (snap < 0 && s.snap >= 0) {
        rebase(s, head, {}, s.snap_taken.seconds, [&](HeadState& t) {
            t.snap = -1;
            end_stack(t, v, wanted, head);
        });
    } else if (snap >= 0) {
        const SnapView& view = v.snaps[static_cast<std::size_t>(snap)];
        if (!nearly_equal(view.offset, s.snap_taken.offset)) {  // set by hand in the app while it is on
            const Offset target = s.ease.target + (view.offset - s.snap_taken.offset);
            s.ease.retarget(target, view.seconds);
        }
        s.snap_taken = view;
        if (stack && !s.stacked) rebase(s, head, s.ease.target, settle, [&](HeadState& t) { measure_from_here(t, head); });
        else if (s.stacked && !v.pivot.apply_to_snap_views) rebase(s, head, s.ease.target, settle, [&](HeadState& t) { end_stack(t, v, wanted, head); });
    }
    s.snap_asked = wanted.snap_asked;
    if (s.idle() && !wanted.pivot && !s.origin) s.anchor.reset();
}

}  // namespace head_view
