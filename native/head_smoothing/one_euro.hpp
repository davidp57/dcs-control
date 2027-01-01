// The One-Euro filter (Casiez, Roussel, Vogel, CHI 2012) on a rigid pose, and the few pose operations the layer needs.
// From dcs-hmd-smoothing, MIT: LICENSE-dcs-hmd-smoothing.txt. No OpenXR and no Windows, so any compiler tests it.
//
// A low-pass whose cutoff rises with the speed: a head at rest is smoothed hard, a turning head hardly at all. The
// orientation steps by a slerp, driven by the angular speed; the position the same way on the vector.
#pragma once

#include <algorithm>
#include <cmath>

namespace head_smoothing {

struct Vec3 { float x{}, y{}, z{}; };
struct Quat { float x{}, y{}, z{}, w{1.0f}; };
// As OpenXR gives it: the pose of a space in its base. a * b is b's pose in a's base when b is given in a.
struct Pose { Quat q; Vec3 p; };

inline Vec3 operator+(Vec3 a, Vec3 b) { return {a.x + b.x, a.y + b.y, a.z + b.z}; }
inline Vec3 operator-(Vec3 a, Vec3 b) { return {a.x - b.x, a.y - b.y, a.z - b.z}; }
inline Vec3 operator*(Vec3 a, float s) { return {a.x * s, a.y * s, a.z * s}; }
inline float length(Vec3 v) { return std::sqrt(v.x * v.x + v.y * v.y + v.z * v.z); }

inline float dot(Quat a, Quat b) { return a.x * b.x + a.y * b.y + a.z * b.z + a.w * b.w; }
inline Quat conjugate(Quat q) { return {-q.x, -q.y, -q.z, q.w}; }
inline Quat negated(Quat q) { return {-q.x, -q.y, -q.z, -q.w}; }
inline Quat operator*(Quat a, Quat b) {
    return {a.w * b.x + a.x * b.w + a.y * b.z - a.z * b.y, a.w * b.y - a.x * b.z + a.y * b.w + a.z * b.x,
            a.w * b.z + a.x * b.y - a.y * b.x + a.z * b.w, a.w * b.w - a.x * b.x - a.y * b.y - a.z * b.z};
}
inline Quat normalized(Quat q) {
    const float n = std::sqrt(dot(q, q));
    return n < 1e-6f ? Quat{} : Quat{q.x / n, q.y / n, q.z / n, q.w / n};
}
inline Vec3 rotate(Quat q, Vec3 v) {
    const Quat r = q * Quat{v.x, v.y, v.z, 0.0f} * conjugate(q);
    return {r.x, r.y, r.z};
}
inline Pose operator*(const Pose& a, const Pose& b) { return {normalized(a.q * b.q), a.p + rotate(a.q, b.p)}; }
inline Pose inverse(const Pose& a) {
    const Quat q = conjugate(a.q);
    return {q, rotate(q, a.p) * -1.0f};
}
// A pose a runtime may call valid and still be unusable: not a number, or no rotation at all.
inline bool usable(const Pose& a) {
    const float n = dot(a.q, a.q);
    return std::isfinite(n) && n > 1e-6f && std::isfinite(a.p.x) && std::isfinite(a.p.y) && std::isfinite(a.p.z);
}

// The angle between two unit quaternions, 0 to pi. By atan2: 2*acos(|dot|) in float cannot tell angles below about 0.04
// degrees apart, the very size of the tremor.
inline float angle_between(Quat a, Quat b) {
    const Quat r = conjugate(a) * b;
    return 2.0f * std::atan2(std::sqrt(r.x * r.x + r.y * r.y + r.z * r.z), std::abs(r.w));
}
inline Quat slerp(Quat a, Quat b, float t) {
    if (dot(a, b) < 0.0f) b = negated(b);
    const float angle = angle_between(a, b) * 0.5f, s = std::sin(angle);
    const float ka = s < 1e-5f ? 1.0f - t : std::sin((1.0f - t) * angle) / s, kb = s < 1e-5f ? t : std::sin(t * angle) / s;
    return normalized({a.x * ka + b.x * kb, a.y * ka + b.y * kb, a.z * ka + b.z * kb, a.w * ka + b.w * kb});
}

struct OneEuro {
    float min_cutoff;  // Hz, the cutoff at rest: lower is smoother, with more lag on a slow move
    float beta;        // Hz per unit of speed (rad/s, or m/s for the position): higher is less lag on a fast move
};

struct Tuning {
    OneEuro rotation{1.0f, 2.0f};
    bool position_enabled{true};
    OneEuro position{0.5f, 20.0f};
    float speed_cutoff{1.0f};  // Hz, the cutoff of the speed estimates
};

// The filter after one sample. A value, not an object with a history: head_filter.hpp continues from any of them.
struct FilterState {
    Pose raw, filtered;
    float angular_speed{}, linear_speed{};
};

// A step larger than this from one sample to the next is no head movement but a recentre or a tracking jump.
inline constexpr float kJumpRadians = 0.5236f;  // 30 degrees
inline constexpr float kJumpMetres = 0.25f;

inline FilterState start(const Pose& raw) {
    const Pose at{normalized(raw.q), raw.p};
    return {at, at, 0.0f, 0.0f};
}
inline bool jumped(const FilterState& from, const Pose& raw) {
    return angle_between(from.raw.q, normalized(raw.q)) > kJumpRadians || length(raw.p - from.raw.p) > kJumpMetres;
}

inline float smoothing_factor(float cutoff, float dt) {
    const float tau = 1.0f / (6.2831853f * std::max(cutoff, 1e-3f));
    return 1.0f / (1.0f + tau / dt);
}

// One sample dt seconds (more than 0) after `from`.
inline FilterState step(const FilterState& from, const Pose& raw, float dt, const Tuning& t) {
    FilterState to;
    to.raw = {normalized(raw.q), raw.p};
    const float speed = smoothing_factor(t.speed_cutoff, dt);
    to.angular_speed = from.angular_speed + speed * (angle_between(from.raw.q, to.raw.q) / dt - from.angular_speed);
    to.filtered.q = slerp(from.filtered.q, to.raw.q, smoothing_factor(t.rotation.min_cutoff + t.rotation.beta * to.angular_speed, dt));
    if (!t.position_enabled) {
        to.filtered.p = to.raw.p;
        return to;
    }
    to.linear_speed = from.linear_speed + speed * (length(to.raw.p - from.raw.p) / dt - from.linear_speed);
    to.filtered.p = from.filtered.p +
        (to.raw.p - from.filtered.p) * smoothing_factor(t.position.min_cutoff + t.position.beta * to.linear_speed, dt);
    return to;
}

}  // namespace head_smoothing
