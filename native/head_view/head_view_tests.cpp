// This Source Code Form is subject to the terms of the Mozilla Public License, v. 2.0. If a copy of the MPL was not
// distributed with this file (LICENSE-VectorXR.txt beside it), You can obtain one at https://mozilla.org/MPL/2.0/.
//
// The calculations of the head view layer without OpenXR and Windows: g++ -std=c++17 native/head_view/head_view_tests.cpp
// Those marked VectorXR are its own tests (layer/tests/config_tests.cpp, pivot_pose_tests.cpp and pivot_snap_tests.cpp at
// commit 5214335, DienerTech LLC), with its numbers.
#include <cstdio>
#include <functional>
#include <string>

#include "history.hpp"
#include "key_reader.hpp"
#include "settings.hpp"

using namespace head_view;

namespace {

int failures{};
void check(bool ok, const std::string& what, double got = 0) {
    std::printf("%s %s (%.6f)\n", ok ? "ok  " : "FAIL", what.c_str(), got);
    if (!ok) ++failures;
}
bool near(double a, double b, double by) { return std::abs(a - b) <= by; }

constexpr std::int64_t kFrame = 11'111'111;
constexpr double kSeconds = kFrame * 1e-9;
Pose looking(double yaw, double pitch = 0, double roll = 0, Vec3 p = {}) {
    return {yaw_rotation(yaw * kDegree) * pitch_rotation(pitch * kDegree) * Quat{0, 0, std::sin(roll * kDegree / 2), std::cos(roll * kDegree / 2)}, p};
}
double yaw_deg(const Pose& p) { return yaw_of(p.q) / kDegree; }
double pitch_deg(const Pose& p) { return pitch_of(p.q) / kDegree; }
double roll_deg(const Pose& p) { return std::atan2(2 * (p.q.w * p.q.z + p.q.x * p.q.y), 1 - 2 * (p.q.z * p.q.z + p.q.x * p.q.x)) / kDegree; }
double degrees_between(const Pose& a, const Pose& b) {
    const Quat q = conjugate(a.q) * b.q;
    return 2 * std::atan2(length({q.x, q.y, q.z}), std::abs(q.w)) / kDegree;
}
bool same(const Pose& a, const Pose& b) { return degrees_between(a, b) < 1e-4 && length(a.p - b.p) < 1e-6; }

// ---- VectorXR: the calculations ---------------------------------------------------------------------------------------
void transition_math() {
    std::puts("-- VectorXR: a transition");
    Transition state;
    const Offset target{1.0, -0.5, 0.1, 0.2, -0.3};
    state.retarget(target, 0.2);
    check(state.active && nearly_equal(state.current, {}), "it begins at the current offset");
    state.advance(0.1);
    check(near(state.current.yaw, 0.5, 1e-4) && near(state.current.right, 0.05, 1e-4), "half way in the middle", state.current.yaw);
    const Offset midpoint = state.current;
    state.retarget({}, 0.1);
    check(nearly_equal(state.start, midpoint), "aimed elsewhere it goes on from where it is");
    state.advance(0.1);
    check(!state.active && nearly_equal(state.current, {}), "and lands exactly");
    state.retarget(target, 0);
    check(state.active && nearly_equal(state.current, {}), "without a duration nothing moves before the next image");
    state.advance(0);
    check(!state.active && nearly_equal(state.current, target), "then it is there");
}
void continuous_math() {
    std::puts("-- VectorXR: the multiplier");
    const auto extra = [](double angle, Axis a) { return continuous_extra(angle * kDegree, a) / kDegree; };
    check(near(30 + extra(30, {1.5, 10, 0}), 40, 1e-9), "30 degrees at x1.5 after 10 give 40", 30 + extra(30, {1.5, 10, 0}));
    check(extra(5, {1.7, 10, 0}) == 0, "nothing inside the deadzone");
    check(near(extra(20, {2, 8, 180}), 12, 1e-9) && near(extra(-20, {2, 8, 180}), -12, 1e-9), "the same to both sides");
    check(extra(8, {2, 8, 180}) == 0 && extra(8.001, {2, 8, 180}) < 0.002, "no step at the edge of the deadzone");
    check(near(extra(90, {3, 8, 30}), 30, 1e-9) && near(extra(90, {3, 8, 0}), 164, 1e-9), "the limit, and 0 for none");
    check(extra(90, {1, 8, 30}) == 0, "x1 adds nothing");
    double gain = advance_gain(0.65, true, 0.2, 0.05);
    check(near(gain, 0.9, 1e-4), "the ramp", gain);
    check(advance_gain(0.9, true, 0.2, 0.05) == 1 && advance_gain(0.1, false, 0.2, 0.05) == 0 && advance_gain(0.3, true, 0, 0) == 1, "and its ends");
    check(near(blend_for(0.5, 1.0 / 90), 0.5, 1e-12) && near(blend_for(0.5, 1.0 / 45), 0.75, 1e-12), "the smoothing is one of time, not of images");
}
void pose_math() {
    std::puts("-- VectorXR: the turned pose");
    HeadState s;
    s.ease.current = {40 * kDegree, 0, 0, 0, 0};
    s.anchor = Vec3{0, 1.2, 0};
    const Pose moved = turned_head(s, looking(0, 0, 0, {0, 1.2, -0.2}));
    check(near(yaw_deg(moved), 40, 1e-6), "the yaw is added", yaw_deg(moved));
    check(length(moved.p - Vec3{-0.2 * std::sin(40 * kDegree), 1.2, -0.2 * std::cos(40 * kDegree)}) < 1e-9, "leaning forward goes where the view looks, about the seat");
    s.ease.current = {30 * kDegree, 20 * kDegree, 0, 0, 0};
    const Pose side = turned_head(s, looking(70, 5, 12, {0, 1.2, 0}));
    check(near(yaw_deg(side), 100, 1e-6) && near(pitch_deg(side), 25, 1e-6) && near(roll_deg(side), 12, 1e-6), "the pitch is about the head's own axis: no roll comes in", roll_deg(side));
    check(near(pitch_deg(turned_head(s, looking(0, 80))), 89, 1e-6), "never past straight up", pitch_deg(turned_head(s, looking(0, 80))));
    check(near(pitch_deg(turned_head(s, looking(0, 89.5))), 89.5, 1e-6), "and a head already there stays");
}

// ---- The state, flown -------------------------------------------------------------------------------------------------
// Each image is one display time through the history, as the layer does it. The head is where `head` says.
struct Sim {
    Views views;
    Wanted wanted;
    Recentre recentre;
    bool runtime_tells{true};
    std::function<Pose(std::int64_t)> head = [](std::int64_t) { return looking(0, 0, 0, {0, 1.2, 0}); };
    History history;
    std::int64_t now{1'000'000'000};
    double most_step{};  // the largest turn of the view from one image to the next, and the largest move
    double most_move{};
    std::optional<Pose> last;

    const Record& at(std::int64_t time) {
        if (const Record* r = history.find(time)) return *r;
        Record r;
        double seconds{};
        r.time = time;
        r.state = history.before(time, seconds);
        advance(r.state, views, wanted, recentre, runtime_tells, time, head(time), true, seconds);
        r.way = turned_head(r.state, head(time)) * inverse(head(time));
        history.add(r);
        return *history.find(time);
    }
    Pose turned(std::int64_t time) { return at(time).way * head(time); }
    Pose fly(double seconds) {
        for (int i = 0; i < static_cast<int>(std::ceil(seconds / kSeconds - 1e-6)); ++i) {
            const Pose view = turned(now += kFrame);
            if (last) {
                most_step = std::max(most_step, degrees_between(*last, view));
                most_move = std::max(most_move, length(last->p - view.p));
            }
            last = view;
        }
        return turned(now);
    }
    Pose turned_now() { return turned(now); }
    void show(int view) { wanted.snap = view; ++wanted.snap_asked; }
    void release() { wanted.snap = -1; }
    void origin(bool set) { wanted.origin = set; ++wanted.origin_asked; }
    void look(double yaw, double pitch = 0, Vec3 p = {0, 1.2, 0}) { head = [=](std::int64_t) { return looking(yaw, pitch, 0, p); }; }
    const HeadState& state() { return at(now).state; }
};
SnapView snap(double yaw, double pitch, double right = 0, double up = 0, double forward = 0, double seconds = 0.5) {
    SnapView v;
    v.defined = true;
    v.offset = {-yaw * kDegree, pitch * kDegree, right / 100, up / 100, forward / 100};
    v.seconds = seconds;
    return v;
}
Sim pivot_on() {
    Sim s;
    s.views.pivot.enabled = s.wanted.pivot = true;
    s.views.pivot.yaw = s.views.pivot.pitch = {2, 10, 0};
    return s;
}
// The view may turn by a transition and by the head, never jump.
void check_smooth(const Sim& s, const std::string& what) {
    check(s.most_step < 9 && s.most_move < 0.03, what + ": no jump", s.most_step);
}

void pivot_follows() {
    std::puts("-- the pivot");
    Sim s = pivot_on();
    s.wanted.pivot = false;
    s.look(-30, 0);
    check(near(yaw_deg(s.fly(0.5)), -30, 1e-9), "off: the head as it is");
    s.wanted.pivot = true;
    s.fly(0.1);
    const double early = yaw_deg(s.turned_now());
    check(early < -30.5 && early > -49, "it comes on over its ramp", early);
    check(near(yaw_deg(s.fly(1)), -50, 1e-3), "x2 after 10: 30 to the right gives 50", yaw_deg(s.turned_now()));
    check(same(s.turned(s.now), s.turned(s.now)), "a time asked again gets the same");
    s.wanted.pivot = false;
    s.fly(1);
    check(same(s.turned_now(), s.head(0)) && s.state().idle() && !s.state().anchor, "and goes again, all of it");
    check_smooth(s, "on and off");

    s = pivot_on();
    s.look(0, 25);
    check(near(pitch_deg(s.fly(2)), 40, 1e-3), "the pitch as well", pitch_deg(s.turned_now()));

    // VectorXR's ramp is smoothed, not linear: half the time is half the way, a tenth much less.
    s = pivot_on();
    s.views.pivot.smoothing = 0;
    s.look(30);
    s.fly(0.35 / 2);
    check(near(yaw_deg(s.turned_now()), 40, 1.5), "half the ramp, half the way", yaw_deg(s.turned_now()));

    // The head swings: the view swings with it and is back where the head is.
    s = pivot_on();
    s.head = [](std::int64_t t) { return looking(60 * std::sin(static_cast<double>(t) * 1e-9), 0, 0, {0.05, 1.2, 0}); };
    s.fly(7);
    check_smooth(s, "a head that swings");
}

void round_and_up() {
    std::puts("-- a head behind and a head straight up");
    const auto turns = [](double from, double to, double pitch, double roll) {
        Sim s = pivot_on();
        s.views.pivot.yaw = s.views.pivot.pitch = {1.5, 8, 120};
        s.views.pivot.pitch.multiplier = 1;
        s.look(from, pitch);
        s.fly(1);
        s.most_step = 0;
        const std::int64_t start = s.now;
        s.head = [=](std::int64_t t) { return looking(from + (to - from) * std::clamp(static_cast<double>(t - start) * 5e-10, 0.0, 1.0), pitch, roll, {0, 1.2, 0}); };
        s.fly(4);
        return s;
    };
    Sim s = turns(160, 200, 0, 0);
    check(s.most_step < 3, "over 180 degrees the view goes on", s.most_step);
    check(near(wrapped((yaw_deg(s.turned_now()) - 296) * kDegree) / kDegree, 0, 1e-3), "further the same way", yaw_deg(s.turned_now()));
    s = turns(0, 360, 0, 0);
    check(s.most_step < 12, "all the way round: no jump", s.most_step);
    check(near(yaw_deg(s.turned_now()), 0, 1e-3), "and ahead is ahead", yaw_deg(s.turned_now()));
    s = pivot_on();
    s.views.pivot.pitch.multiplier = 1;
    s.look(17, 70);
    s.fly(1);
    const std::int64_t start = s.now;
    s.head = [=](std::int64_t t) { return looking(17, 70 + 40 * std::clamp(static_cast<double>(t - start) * 5e-10, 0.0, 1.0), 0, {0, 1.2, 0}); };
    s.fly(4);
    check(s.most_step < 9, "over the top: no jump", s.most_step);
}

void snap_views() {
    std::puts("-- snap views");
    Sim s;
    s.views.snaps[0] = snap(120, -20, 10, 5, -3);
    s.views.snaps[1] = snap(-170, 10);
    s.look(-5, 3);
    s.fly(0.1);
    s.show(0);
    s.fly(0.05);
    check(yaw_deg(s.turned_now()) > -60, "it is a transition", yaw_deg(s.turned_now()));
    Pose p = s.fly(0.6);
    check(near(yaw_deg(p), -120, 1e-6) && near(pitch_deg(p), -20, 1e-6), "the view of the settings, wherever the head was: right is right", yaw_deg(p));
    check(length(p.p - Vec3{0.10, 1.25, 0.03}) < 1e-9, "and its place", p.p.x);
    s.look(-15, 3);
    check(near(yaw_deg(s.fly(0.02)), -130, 1e-6), "the head looks around in it", yaw_deg(s.turned_now()));
    s.look(-5, 3);
    s.fly(0.02);
    s.show(1);
    s.fly(0.25);
    const double between = yaw_deg(s.turned_now());
    check(between < -120 || between > 170, "to the next view the short way round, over the back", between);
    p = s.fly(0.5);
    check(near(yaw_deg(p), 170, 1e-6), "and there", yaw_deg(p));
    s.release();
    check(same(s.fly(0.6), s.head(0)) && s.state().idle(), "released: the head again");
    check(s.most_step < 10.001, "never a jump but the head's own 10 degrees", s.most_step);

    // VectorXR: zero durations.
    s.views.snaps[0].seconds = 0;
    s.show(0);
    const Pose before = s.turned_now();
    check(same(before, s.head(0)), "pressed within an image: that image keeps its head");
    s.fly(0.02);
    check(near(yaw_deg(s.turned_now()), -120, 1e-6), "without a transition it is there at once", yaw_deg(s.turned_now()));
    s.release();
    s.fly(0.03);
    check(same(s.turned_now(), s.head(0)) && s.state().idle(), "and gone at once");

    // Pressed again on the way out.
    s.views.snaps[0].seconds = 0.5;
    s.most_step = 0;
    s.show(0); s.fly(0.3); s.release(); s.fly(0.2); s.show(0);
    check(near(yaw_deg(s.fly(0.6)), -120, 1e-6), "pressed again on the way out");
    check(s.most_step < 5, "still no jump", s.most_step);

    // VectorXR: edits while the view is on.
    s.views.snaps[0].offset.yaw = -100 * kDegree;
    s.fly(0.05);
    check(yaw_deg(s.turned_now()) < -115, "changed in the settings while it is on: it glides", yaw_deg(s.turned_now()));
    check(near(yaw_deg(s.fly(0.6)), -100, 1e-6), "to the new view", yaw_deg(s.turned_now()));
    s.views.snaps[0].defined = false;
    check(same(s.fly(0.6), s.head(0)), "and taken out of the settings it ends");
}

void snap_and_pivot() {
    std::puts("-- a snap view with the pivot on");
    for (const bool stacked : {false, true}) {
        const std::string mode = stacked ? "motion in snap views" : "snap view alone";
        Sim s = pivot_on();
        s.views.pivot.apply_to_snap_views = stacked;
        s.views.snaps[0] = snap(90, 0, 10);
        s.views.snaps[1] = snap(-60, 30);
        s.look(-30);
        s.fly(1);
        s.show(0);
        s.fly(0.02);
        check(near(yaw_deg(s.turned_now()), -50, 2), mode + ": it starts from the turned view", yaw_deg(s.turned_now()));
        check(near(yaw_deg(s.fly(0.6)), -90, 1e-6), mode + ": the view", yaw_deg(s.turned_now()));
        const auto turn_to = [&](double from, double to) {
            const std::int64_t start = s.now;
            s.head = [=](std::int64_t t) { return looking(from + (to - from) * std::clamp(static_cast<double>(t - start) * 2e-9, 0.0, 1.0), 0, 0, {0, 1.2, 0}); };
            return s.fly(0.8);
        };
        // 30 more: x2 after 10 from where it was pressed gives 20 on top.
        check(near(yaw_deg(turn_to(-30, -60)), stacked ? -140 : -120, 1e-3), mode + ": the head in it", yaw_deg(s.turned_now()));
        s.show(1);
        check(near(yaw_deg(s.fly(0.7)), 60, 1e-6) && near(pitch_deg(s.turned_now()), 30, 1e-6), mode + ": the next one", yaw_deg(s.turned_now()));
        s.release();
        check(near(yaw_deg(s.fly(0.7)), -110, 1e-3) && near(pitch_deg(s.turned_now()), 0, 1e-6), mode + ": back to the pivot of this head", yaw_deg(s.turned_now()));
        check(s.state().snap < 0 && !s.state().stacked && !s.state().ease.active, mode + ": nothing left of it");
        check_smooth(s, mode);

        // VectorXR: the pivot switched while the view is on.
        turn_to(-60, -30);
        s.show(0);
        s.fly(0.6);
        turn_to(-30, -60);
        s.wanted.pivot = false;
        check(near(yaw_deg(s.fly(0.6)), -120, 1e-6), mode + ": pivot off in the view", yaw_deg(s.turned_now()));
        s.wanted.pivot = true;
        check(near(yaw_deg(s.fly(0.6)), -120, 1e-6), mode + ": on again, measured from here", yaw_deg(s.turned_now()));
        check(near(yaw_deg(turn_to(-60, -90)), stacked ? -170 : -150, 1e-3), mode + ": and it is on", yaw_deg(s.turned_now()));
        check_smooth(s, mode + ", pivot switched");
    }
    // VectorXR: from a pitch at its limit the view starts to move at once.
    Sim s = pivot_on();
    s.views.pivot.pitch = {3, 0, 0};
    s.views.snaps[0] = snap(0, 0);
    s.look(0, 60);
    s.fly(1);
    check(near(pitch_deg(s.turned_now()), 89, 1e-6), "the pitch at its limit", pitch_deg(s.turned_now()));
    s.show(0);
    s.fly(0.1);
    check(pitch_deg(s.turned_now()) < 85, "a snap view leaves it at once", pitch_deg(s.turned_now()));
}

void origins() {
    std::puts("-- the origin");
    Sim s = pivot_on();
    s.views.snaps[0] = snap(90, 0, 0, 0, 20);
    s.look(40);
    check(near(yaw_deg(s.fly(1)), 70, 1e-3), "without one, ahead is the headset's own", yaw_deg(s.turned_now()));
    s.most_step = 0;
    s.origin(true);
    s.fly(0.03);
    check(yaw_deg(s.turned_now()) > 60, "set: the view goes there, it does not jump", yaw_deg(s.turned_now()));
    check(near(yaw_deg(s.fly(1)), 40, 1e-3), "ahead is where the head was", yaw_deg(s.turned_now()));
    check_smooth(s, "set");
    s.look(10);
    check(near(yaw_deg(s.fly(1)), -10, 1e-3), "and the pivot counts from there", yaw_deg(s.turned_now()));
    s.show(0);
    check(near(yaw_deg(s.fly(1)), -50, 1e-3), "a snap view too", yaw_deg(s.turned_now()));
    // 20 cm ahead of the origin, which looks 40 to the left.
    check(length(s.turned_now().p - Vec3{-0.2 * std::sin(40 * kDegree), 1.2, -0.2 * std::cos(40 * kDegree)}) < 1e-6, "and its place");
    s.release();
    s.fly(1);
    s.most_step = 0;
    s.origin(false);
    check(near(yaw_deg(s.fly(1)), 10, 1e-3), "released: the headset's own again", yaw_deg(s.turned_now()));
    check_smooth(s, "released");

    // Set from a pushed head, with a view on: the place goes over as smoothly as the turn.
    s = pivot_on();
    s.look(50, 10, {0, 1.2, 0});
    s.fly(1);
    s.look(50, 10, {0.3, 1.1, -0.2});
    s.runtime_tells = true;
    s.fly(0.5);
    s.most_move = s.most_step = 0;
    s.origin(true);
    s.fly(1);
    check(s.most_move < 0.03 && s.most_step < 5, "the place goes over as smoothly", s.most_move);
    check(length(s.turned_now().p - s.head(0).p) < 1e-6, "and the seat is where the head was");
}

void recentres() {
    std::puts("-- a recentre");
    // The runtime makes where the head is the new zero: in LOCAL the head jumps back to ahead.
    for (const bool told : {true, false}) {
        const std::string how = told ? "told by the runtime" : "not told";
        Sim s = pivot_on();
        s.runtime_tells = told;
        s.look(30, 0, {0.5, 1.5, 0.4});
        s.fly(1);
        s.origin(true);
        s.fly(1);
        s.look(50, 0, {0.5, 1.5, 0.4});
        s.fly(1);
        check(near(yaw_deg(s.turned_now()), 60, 1e-3), how + ": with an origin set", yaw_deg(s.turned_now()));
        const std::int64_t change = s.now + kFrame / 2;
        if (told) s.recentre = {1, change};
        s.look(0, 0, {0, 0, 0});
        s.fly(1);
        check(same(s.turned_now(), s.head(0)), how + ": ahead and the seat are the new ones", yaw_deg(s.turned_now()));
        s.look(25, 0, {0, 0, 0});
        s.fly(1);
        check(near(yaw_deg(s.turned_now()), 40, 1e-3) && length(s.turned_now().p) < 1e-6, how + ": and the pivot turns about it", length(s.turned_now().p));
    }
    // VectorXR: a recentre in a snap view with the motion in it.
    Sim s = pivot_on();
    s.views.pivot.apply_to_snap_views = true;
    s.views.snaps[0] = snap(90, 0);
    s.fly(0.5);
    s.show(0);
    s.fly(1);
    s.look(-40);
    s.fly(1);
    const double before = yaw_deg(s.turned_now()) + 40;  // what is added
    s.recentre = {1, s.now + 1};
    s.look(0);
    s.fly(0.02);
    check(near(yaw_deg(s.turned_now()), before, 2), "in a snap view what was added stays at first", yaw_deg(s.turned_now()));
    check(near(yaw_deg(s.fly(1)), -90, 1e-6), "and the motion in it eases out", yaw_deg(s.turned_now()));

    // A turned head that moves as heads do is no recentre.
    s = pivot_on();
    s.runtime_tells = false;
    s.look(40);
    s.fly(0.5);
    const Vec3 seat = *s.state().anchor;
    const std::int64_t start = s.now;
    s.head = [=](std::int64_t t) { return looking(40, 0, 0, {std::min(0.4, static_cast<double>(t - start) * 2e-9), 1.2, 0}); };
    s.fly(1);
    check(length(*s.state().anchor - seat) < 1e-9, "a fast lean is no recentre");
}

void anchor_follows() {
    std::puts("-- a headset that lay on the desk");
    Sim s = pivot_on();
    s.runtime_tells = true;
    s.look(0, 0, {1, 0.7, -0.5});
    s.fly(1);
    s.look(0, 0, {0, 1.2, 0});
    s.fly(40);
    s.look(60);
    s.fly(1);
    check(length(s.turned_now().p - s.head(0).p) < 0.002, "the view turns where the head is, not about the desk", length(s.turned_now().p - s.head(0).p));
}

void times_out_of_order() {
    std::puts("-- several images on their way");
    Sim s = pivot_on();
    s.views.snaps[0] = snap(90, 0);
    s.head = [](std::int64_t t) { return looking(40 * std::sin(static_cast<double>(t) * 2e-9), 0, 0, {0, 1.2, 0}); };
    s.fly(1);
    s.show(0);
    Sim plain = s;
    const std::int64_t ahead = s.now + 4 * kFrame;
    const Pose later = s.turned(ahead);
    bool untouched = true;
    for (int i = 0; i < 3; ++i) {
        untouched = untouched && same(s.fly(kSeconds), plain.fly(kSeconds));
        s.turned(s.now - kFrame / 2);
    }
    check(untouched, "a later time moves nothing before it, and an older one nothing after it");
    check(same(s.turned(ahead), later), "and it keeps its answer");
    s.fly(1);
    check(s.most_step < 9, "flown on from there: no jump", s.most_step);
}

void sleeping() {
    std::puts("-- nothing wanted");
    HeadState s;
    Wanted wanted;
    check(s.asleep(wanted), "nothing has to be known of the head");
    wanted.origin_asked = 1;
    wanted.origin = true;
    check(!s.asleep(wanted), "until something is asked");
    advance(s, {}, wanted, {}, true, 1, looking(20), true, 0.01);
    check(!s.asleep(wanted) && s.idle(), "an origin is looked after, though nothing is added");
}

// ---- The history ------------------------------------------------------------------------------------------------------
void history() {
    std::puts("-- which head an image was drawn from");
    History h;
    std::array<std::array<RawPose, 4>, 6> drawn{};
    for (int i = 0; i < 6; ++i) {
        Record r;
        r.time = 1000 + i * kFrame;
        r.turned = true;
        h.add(r);
        Given g;
        g.space = 7;
        g.count = 4;
        for (std::size_t k = 0; k < 4; ++k) drawn[static_cast<std::size_t>(i)][k] = g.turned[k] = raw_of(looking(10 * i, static_cast<double>(k), 0, {0.03 * static_cast<double>(k % 2), 0, 0}));
        h.gave(r.time, g);
    }
    const auto time_of = [&](std::int64_t time, std::uint64_t space, const RawPose* poses, std::size_t count) {
        const auto d = h.drawn_from(time, space, poses, count);
        return d.record ? (d.record->time - 1000) / kFrame : -1;
    };
    check(time_of(1000 + 5 * kFrame, 7, drawn[2].data(), 4) == 2, "by its views, whatever time it names");
    check(time_of(1000 + 5 * kFrame, 7, drawn[2].data(), 2) == 2, "two of four views are enough");
    std::array<RawPose, 2> moved{drawn[3][0], drawn[3][1]};
    moved[0].v[4] += 0.004f;
    check(time_of(1000, 7, moved.data(), 2) == 3, "an eye that a layer above moved");
    const RawPose stranger = raw_of(looking(123));
    check(time_of(1000 + 4 * kFrame, 7, &stranger, 1) == 4, "else by its time");
    check(time_of(1000 + 4 * kFrame + 2000, 7, &stranger, 1) == 4, "the nearest one");
    check(time_of(1000 + 4 * kFrame, 8, drawn[2].data(), 2) == 4, "views of another space say nothing");
    check(time_of(1000 + 300 * kFrame, 7, &stranger, 1) == -1, "and none when none is near");

    h.recentred(1000 + 4 * kFrame);
    check(!h.find(1000 + 4 * kFrame) && h.find(1000 + 3 * kFrame), "after a recentre a time is asked anew");
    check(time_of(1000, 7, drawn[5].data(), 2) == 5, "and images from before it are still known");
    for (int i = 0; i < 1000; ++i) {
        Record r;
        r.time = 2'000'000'000 + i;
        h.add(r);
    }
    check(!h.find(1000) && h.find(2'000'000'999) && h.newest()->time == 2'000'000'999, "old ones go");
    double seconds{};
    h.before(2'000'000'999 + kFrame, seconds);
    check(near(seconds, kSeconds, 1e-12), "the time since the one before", seconds);
}

// ---- The keys ---------------------------------------------------------------------------------------------------------
void keys() {
    std::puts("-- the keys");
    using namespace dcsvr_head_keys;
    Block b{};
    KeyReader reader;
    Views views;
    views.pivot.enabled = true;
    views.snaps[0] = snap(10, 0);
    views.snaps[1] = snap(20, 0);
    views.snaps[2] = snap(30, 0);
    views.snaps[1].hold = views.snaps[2].hold = true;
    Wanted wanted;
    std::array<bool, kSnapViews> held{};
    std::uint64_t ms = 1000;
    const auto look = [&] { ++b.beat; apply_keys(wanted, reader.read(b, ms += 11), held, views); };
    b.presses[0] = 5;
    look();
    check(!wanted.pivot, "a block nobody wrote says nothing");
    b.magic = kMagic; b.version = kVersion; b.size = sizeof b; b.generation = 1;
    look();
    check(!wanted.pivot, "presses from before count for nothing");
    ++b.presses[action::pivot];
    look();
    check(wanted.pivot, "a press");
    look();
    check(wanted.pivot, "counts once");
    b.presses[action::pivot] += 2;
    look();
    check(wanted.pivot, "two between two images are on and off again");
    b.held[action::pivot_hold] = 1;
    look();
    look();
    check(!wanted.pivot, "held, its other key turns it off");
    b.held[action::pivot_hold] = 0;
    look();
    check(wanted.pivot, "and let go, it is on again");
    ++b.presses[action::pivot];
    look();
    b.held[action::pivot_hold] = 1;
    look();
    look();
    check(wanted.pivot, "off, holding turns it on");
    ++b.presses[action::pivot];
    look();
    check(!wanted.pivot, "switched while it is held");
    b.held[action::pivot_hold] = 0;
    look();
    check(wanted.pivot, "what was switched stays");
    views.pivot.enabled = false;
    wanted.pivot = false;
    b.held[action::pivot_hold] = 1;
    look();
    b.held[action::pivot_hold] = 0;
    look();
    check(!wanted.pivot, "without the pivot it does nothing");
    views.pivot.enabled = true;
    b.held[action::pivot_hold] = 1;
    for (int i = 0; i < 60; ++i) apply_keys(wanted, reader.read(b, ms += 11), held, views);
    check(!wanted.pivot, "the app gone, it is let go");
    b.held[action::pivot_hold] = 0;
    look();
    wanted.pivot = true;

    ++b.presses[action::set_origin];
    look();
    check(wanted.origin && wanted.origin_asked == 1, "the origin");
    ++b.presses[action::release_origin];
    look();
    check(!wanted.origin && wanted.origin_asked == 2, "and its release");

    ++b.presses[action::snap_view_1];
    look();
    check(wanted.snap == 0, "a snap view to switch");
    look();
    ++b.presses[action::snap_view_1];
    look();
    check(wanted.snap == -1, "off with the second press");
    b.held[action::snap_view_1 + 1] = 1;
    look();
    look();
    check(wanted.snap == 1, "one to hold");
    b.held[action::snap_view_1 + 2] = 1;
    look();
    check(wanted.snap == 2, "another takes over");
    b.held[action::snap_view_1 + 2] = 0;
    look();
    check(wanted.snap == -1, "and the first does not come back");
    b.held[action::snap_view_1 + 1] = 0;
    look();
    b.held[action::snap_view_1 + 1] = 1;
    look();
    check(wanted.snap == 1, "held again");
    b.held[action::snap_view_1 + 9] = 1;
    ++b.presses[action::snap_view_1 + 9];
    look();
    check(wanted.snap == 1, "a view that is not set up does nothing");

    for (int i = 0; i < 40; ++i) apply_keys(wanted, reader.read(b, ms += 11), held, views);
    check(wanted.snap == 1, "the app late by less than half a second");
    for (int i = 0; i < 10; ++i) apply_keys(wanted, reader.read(b, ms += 11), held, views);
    check(wanted.snap == -1, "the app gone: nothing stays held");
    KeyReader second;
    std::array<bool, kSnapViews> none{};
    apply_keys(wanted, second.read(b, ms), none, views);
    apply_keys(wanted, second.read(b, ms += 11), none, views);
    check(wanted.snap == -1, "nor for a DCS that starts after it");
    wanted.pivot = false;
    for (std::uint32_t& count : b.presses) count = 0;
    const unsigned origins_before = wanted.origin_asked;
    look();
    check(!wanted.pivot && wanted.origin_asked == origins_before, "counts that went back are no presses: an app is taking over");
    apply_keys(wanted, [] { Keys k; k.presses[action::set_origin] = 1; return k; }(), none, {});
    check(wanted.origin_asked == origins_before, "no origin while nothing is on");
    b.generation = 2;
    look();
    b.presses[action::pivot] = 1;
    look();
    check(wanted.pivot, "an app that starts anew counts from there");
    look();
    check(wanted.snap == 1, "and what is held now counts");
}

void settings() {
    std::puts("-- HeadView.ini");
    Settings s = parse_settings("");
    check(!s.views.any() && s.problems.empty() && s.views.pivot.yaw.multiplier == 1.5 && s.views.pivot.yaw.max_extra == 120, "nothing set: off, with the defaults");
    s = parse_settings("\xEF\xBB\xBF; a note\r\n[pivot]\r\nENABLED = 1\r\nActiveAtStart=1\r\nYawMultiplier=2.25\r\nYawDeadzone=12\r\nYawMaxExtra=90\r\nPitchMultiplier=1.2\r\n"
        "PitchDeadzone=5\r\nPitchMaxExtra=40\r\nRampSeconds=0.5\r\nSmoothing=0.4\r\nApplyToSnapViews=1\r\nYawMultiplier=3\r\n"
        "[SnapView1]\r\nName=Left MFD\r\nYaw=-35\r\nPitch=-40\r\nRightCm=-5\r\nUpCm=2\r\nForwardCm=15\r\nTransitionSeconds=0.25\r\nHold=1\r\n[SnapView16]\r\nYaw=170\r\n");
    const PivotSettings& p = s.views.pivot;
    check(p.enabled && p.active_at_start && p.apply_to_snap_views && p.ramp_seconds == 0.5 && p.smoothing == 0.4, "the pivot");
    check(p.yaw.multiplier == 2.25 && p.yaw.deadzone == 12 && p.yaw.max_extra == 90 && p.pitch.multiplier == 1.2 && p.pitch.deadzone == 5 && p.pitch.max_extra == 40, "its two axes; the first of two alike counts");
    const SnapView& one = s.views.snaps[0];
    check(one.defined && one.hold && one.seconds == 0.25 && s.names[0] == "Left MFD", "a snap view");
    check(nearly_equal(one.offset, {35 * kDegree, -40 * kDegree, -0.05, 0.02, 0.15}), "its view: left is positive in OpenXR", one.offset.yaw / kDegree);
    check(!s.views.snaps[1].defined && s.views.snaps[15].defined && !s.views.snaps[15].hold && s.problems.empty(), "only those in the file");
    s = parse_settings("[Pivot]\nEnabled=0\n[SnapView3]\n");
    check(s.views.any(), "snap views without the pivot");
    s = parse_settings("[Pivot]\nEnabled=1\nYawMultiplier=9\nSmoothing=much\nRampSeconds=1,5\nPitchDeadzone=nan\n[SnapView2]\nYaw=500\n");
    check(s.views.pivot.yaw.multiplier == 3 && s.views.pivot.smoothing == 0.2 && s.views.pivot.ramp_seconds == 0.35 && s.views.pivot.pitch.deadzone == 8, "what is out of range or no number");
    check(s.problems.size() == 5 && nearly_equal(s.views.snaps[1].offset, {-kPi, 0, 0, 0, 0}), "and the log gets to know", static_cast<double>(s.problems.size()));
}

}  // namespace

int main() {
    std::setvbuf(stdout, nullptr, _IONBF, 0);  // a crash leaves what was said before it
    transition_math();
    continuous_math();
    pose_math();
    pivot_follows();
    round_and_up();
    snap_views();
    snap_and_pivot();
    origins();
    recentres();
    anchor_follows();
    times_out_of_order();
    sleeping();
    history();
    keys();
    settings();
    std::printf("%d failed\n", failures);
    return failures ? 1 : 0;
}
