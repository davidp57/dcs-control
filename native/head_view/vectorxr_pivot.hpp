// This Source Code Form is subject to the terms of the Mozilla Public License, v. 2.0. If a copy of the MPL was not
// distributed with this file (LICENSE-VectorXR.txt beside it), You can obtain one at https://mozilla.org/MPL/2.0/.
//
// The calculations of VectorXR's Pivot and Snap Views, by DienerTech LLC (https://github.com/DienerTech/vectorxr, commit
// 5214335: layer/src/math/pivot_view.cpp, pivot_yaw.cpp and parts of layer/src/openxr_layer.cpp), brought together in one
// header for DCS Control. Changed: double throughout, a Pose of its own, and no soft deadzone, stepped mode or Position
// Assist. The signs inside are OpenXR's: positive yaw turns left, positive pitch turns up.
#pragma once

#include <algorithm>
#include <cmath>

namespace head_view {

constexpr double kPi = 3.14159265358979323846;
constexpr double kDegree = kPi / 180.0;
constexpr double kMaxPitchOffset = 85.0 * kDegree;

// ---- Poses ------------------------------------------------------------------------------------------------------------
struct Vec3 { double x{}, y{}, z{}; };
struct Quat { double x{}, y{}, z{}, w{1}; };
struct Pose { Quat q; Vec3 p; };  // a * b: b's pose, which is given in a, in what a is given in

inline Vec3 operator+(const Vec3& a, const Vec3& b) { return {a.x + b.x, a.y + b.y, a.z + b.z}; }
inline Vec3 operator-(const Vec3& a, const Vec3& b) { return {a.x - b.x, a.y - b.y, a.z - b.z}; }
inline double length(const Vec3& v) { return std::sqrt(v.x * v.x + v.y * v.y + v.z * v.z); }

inline Quat operator*(const Quat& a, const Quat& b) {
    return {a.w * b.x + a.x * b.w + a.y * b.z - a.z * b.y, a.w * b.y - a.x * b.z + a.y * b.w + a.z * b.x,
        a.w * b.z + a.x * b.y - a.y * b.x + a.z * b.w, a.w * b.w - a.x * b.x - a.y * b.y - a.z * b.z};
}
inline Quat conjugate(const Quat& q) { return {-q.x, -q.y, -q.z, q.w}; }
inline Quat normalized(const Quat& q) {
    const double n = std::sqrt(q.x * q.x + q.y * q.y + q.z * q.z + q.w * q.w);
    return n > 0 ? Quat{q.x / n, q.y / n, q.z / n, q.w / n} : Quat{};
}
inline Vec3 rotate(const Quat& q, const Vec3& v) {
    const Quat r = q * Quat{v.x, v.y, v.z, 0} * conjugate(q);
    return {r.x, r.y, r.z};
}
inline Pose operator*(const Pose& a, const Pose& b) { return {normalized(a.q * b.q), a.p + rotate(a.q, b.p)}; }
inline Pose inverse(const Pose& a) {
    const Quat q = conjugate(a.q);
    return {q, rotate(q, {-a.p.x, -a.p.y, -a.p.z})};
}

inline Quat yaw_rotation(double radians) { return {0, std::sin(radians / 2), 0, std::cos(radians / 2)}; }
inline Quat pitch_rotation(double radians) { return {std::sin(radians / 2), 0, 0, std::cos(radians / 2)}; }
inline double yaw_of(const Quat& q) { return std::atan2(2 * (q.w * q.y + q.x * q.z), 1 - 2 * (q.y * q.y + q.x * q.x)); }
inline double pitch_of(const Quat& q) { return std::asin(std::clamp(2 * (q.w * q.x - q.z * q.y), -1.0, 1.0)); }
inline double wrapped(double radians) { return std::remainder(radians, 2 * kPi); }

// The rotation that adds `yaw` and `pitch` to a head that faces `heading`. The pitch is about the head's own right axis:
// about the space's X axis it would roll the view of a pilot who looks to the side.
inline Quat extra_rotation(double heading, double yaw, double pitch) {
    return yaw_rotation(heading + yaw) * pitch_rotation(pitch) * yaw_rotation(-heading);
}

// ---- What is added to the head ----------------------------------------------------------------------------------------
struct Offset { double yaw{}, pitch{}, right{}, up{}, forward{}; };  // radians, metres

inline Offset operator+(const Offset& a, const Offset& b) {
    return {a.yaw + b.yaw, a.pitch + b.pitch, a.right + b.right, a.up + b.up, a.forward + b.forward};
}
inline Offset operator-(const Offset& a, const Offset& b) {
    return {a.yaw - b.yaw, a.pitch - b.pitch, a.right - b.right, a.up - b.up, a.forward - b.forward};
}
inline bool nearly_equal(const Offset& a, const Offset& b, double epsilon = 1e-7) {
    return std::abs(a.yaw - b.yaw) <= epsilon && std::abs(a.pitch - b.pitch) <= epsilon && std::abs(a.right - b.right) <= epsilon &&
        std::abs(a.up - b.up) <= epsilon && std::abs(a.forward - b.forward) <= epsilon;
}
// OpenXR looks down -Z.
inline Vec3 translation_of(const Offset& o) { return {o.right, o.up, -o.forward}; }

inline double smooth_step(double t) { return t * t * (3 - 2 * t); }

// An offset on its way to another one. Retargeting never moves `current`: every change, an instant one too, comes with the
// next advance(), so what was already answered stays true.
struct Transition {
    Offset start, current, target;
    double elapsed{}, duration{};
    bool active{};

    double remaining() const { return active ? std::max(0.0, duration - elapsed) : 0.0; }
    void retarget(Offset to, double seconds) {
        // The short way round.
        to.yaw = current.yaw + wrapped(to.yaw - current.yaw);
        start = current;
        target = to;
        elapsed = 0;
        duration = std::max(0.0, seconds);
        active = !nearly_equal(current, target);
        if (!active) current = target;
    }
    void advance(double seconds) {
        if (!active) return;
        elapsed += std::max(0.0, seconds);
        const double t = duration <= 0 ? 1.0 : std::clamp(elapsed / duration, 0.0, 1.0);
        const double eased = smooth_step(t);
        const auto between = [eased](double a, double b) { return a + (b - a) * eased; };
        current = {between(start.yaw, target.yaw), between(start.pitch, target.pitch), between(start.right, target.right),
            between(start.up, target.up), between(start.forward, target.forward)};
        if (t >= 1) {
            current = target;
            active = false;
        }
    }
};

// ---- Pivot ------------------------------------------------------------------------------------------------------------
struct Axis { double multiplier{1.5}, deadzone{8}, max_extra{120}; };  // degrees; max_extra 0 is no limit

// What a head turned by `angle` gets on top. At the edge of the deadzone it is 0 and grows from there, so nothing jumps.
inline double continuous_extra(double angle, const Axis& axis) {
    double extra = std::max(0.0, std::abs(angle) - std::max(0.0, axis.deadzone) * kDegree) * std::max(0.0, axis.multiplier - 1);
    if (axis.max_extra > 0) extra = std::min(extra, axis.max_extra * kDegree);
    return std::copysign(extra, angle);
}

// The part of the way to go in `seconds`; `smoothing` is what is left of it after one frame at 90 Hz.
inline double blend_for(double smoothing, double seconds) {
    const double kept = std::clamp(smoothing, 0.0, 0.95);
    if (seconds <= 0) return 0;
    return std::clamp(1 - std::pow(kept, seconds * 90), 0.0, 1.0);
}

inline double advance_gain(double gain, bool engaged, double ramp_seconds, double seconds) {
    const double target = engaged ? 1.0 : 0.0;
    if (ramp_seconds <= 0) return target;
    const double step = std::max(0.0, seconds) / ramp_seconds;
    return target > gain ? std::min(target, gain + step) : std::max(target, gain - step);
}

}  // namespace head_view
