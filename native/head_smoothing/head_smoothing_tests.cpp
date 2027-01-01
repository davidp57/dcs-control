// The filter, its answers per display time and the settings, without OpenXR or Windows:
//   g++ -std=c++17 -Wall -Wextra -Werror head_smoothing_tests.cpp && ./a.out
// What the layer does with them inside OpenXR: head_smoothing_harness.cpp.
#include <cstdio>
#include <random>

#include "head_filter.hpp"
#include "settings.hpp"

using namespace head_smoothing;

namespace {

int failures = 0;
void check(bool ok, const char* what, double got = 0) {
    std::printf("%s %s (%.5f)\n", ok ? "ok  " : "FAIL", what, got);
    if (!ok) ++failures;
}

constexpr float kDegree = 0.01745329f;
constexpr std::int64_t kFrame = 11'111'111;  // 90 Hz
const Tuning kTuning;                        // the defaults of HeadSmoothing.ini

float degrees(Quat a, Quat b) { return angle_between(a, b) / kDegree; }
Pose head(double yaw, double pitch = 0, Vec3 p = {0, 1.2f, 0}) {
    const float y = static_cast<float>(yaw) * kDegree / 2, x = static_cast<float>(pitch) * kDegree / 2;
    return {Quat{0, std::sin(y), 0, std::cos(y)} * Quat{std::sin(x), 0, 0, std::cos(x)}, p};
}
bool same(const Pose& a, const Pose& b) {
    return a.q.x == b.q.x && a.q.y == b.q.y && a.q.z == b.q.z && a.q.w == b.q.w && a.p.x == b.p.x && a.p.y == b.p.y && a.p.z == b.p.z;
}
// A head held still: 0.1 degrees and 0.3 mm at 6 Hz, a heartbeat's and the neck's size.
Pose tremor(double seconds) {
    const double wave = std::sin(6.2831853 * 6.0 * seconds);
    return head(0.1 * wave, 0, {static_cast<float>(0.0003 * wave), 1.2f, 0});
}

void pose_arithmetic() {
    const Pose a = head(30, -10, {0.1f, 1.2f, -0.3f}), b = head(-70, 20, {1, 0, 2});
    const Pose back = inverse(a) * (a * b);
    check(degrees(back.q, b.q) < 1e-3f && length(back.p - b.p) < 1e-5f, "inverse(a) * (a * b) is b");
    const Vec3 left = rotate(head(90).q, {0, 0, -1});  // OpenXR: -z ahead, +x right, a positive yaw turns left
    check(std::abs(left.x + 1) < 1e-5f, "a yaw of 90 degrees looks left", left.x);
    check(std::abs(degrees(head(0).q, head(0.004).q) - 0.004f) < 0.0005f, "an angle of 0.004 degrees is seen", degrees(head(0).q, head(0.004).q));
}

void tremor_is_reduced() {
    HeadFilter f;
    double raw = 0, filtered = 0, raw_p = 0, filtered_p = 0;
    for (int i = 0; i < 900; ++i) {
        const Pose in = tremor(i / 90.0), out = f.locate(i * kFrame, in, kTuning);
        if (i < 180) continue;
        raw += std::pow(degrees(in.q, head(0).q), 2);
        filtered += std::pow(degrees(out.q, head(0).q), 2);
        raw_p += in.p.x * in.p.x;
        filtered_p += out.p.x * out.p.x;
    }
    check(std::sqrt(raw / filtered) > 4, "tremor: the rotation is at least 4 times smaller", std::sqrt(raw / filtered));
    check(std::sqrt(raw_p / filtered_p) > 4, "tremor: the position is at least 4 times smaller", std::sqrt(raw_p / filtered_p));
}

void fast_moves_keep_up() {
    HeadFilter f;
    float turn = 0, slide = 0;
    for (int i = 0; i < 180; ++i) {
        const Pose in = head(-80 + 90 * i / 90.0, 0, {static_cast<float>(0.5 * i / 90.0), 1.2f, 0});
        const Pose out = f.locate(i * kFrame, in, kTuning);
        turn = degrees(in.q, out.q);
        slide = length(in.p - out.p);
    }
    check(turn < 4, "a turn of 90 degrees/s lags less than 4 degrees", turn);
    check(slide < 0.01f, "a move of 0.5 m/s lags less than 1 cm", slide);
    // And the head that stops is reached, without an overshoot.
    const Pose stop = head(95, 0, {1, 1.2f, 0});
    float before = 1000;
    bool closer = true;
    Pose out;
    for (int i = 180; i < 360; ++i) {
        out = f.locate(i * kFrame, stop, kTuning);
        const float rest = degrees(out.q, stop.q);
        closer = closer && rest <= before + 1e-3f;
        before = rest;
    }
    check(closer && before < 0.05f, "a stopped head is reached without an overshoot", before);
}

void starts_over() {
    HeadFilter f;
    std::int64_t t = 0;
    const auto settle = [&] { for (int i = 0; i < 90; ++i) f.locate(t += kFrame, tremor(i / 90.0), kTuning); };
    settle();
    const Pose far = head(120, 0, {0.5f, 1.2f, 0});
    check(degrees(f.locate(t += kFrame, far, kTuning).q, far.q) < 1e-3f && f.jumps() == 1, "a tracking jump is taken at once");
    f.clear();
    settle();
    const Pose moved = head(5);  // too small for a jump
    check(degrees(f.locate(t += 300'000'000, moved, kTuning).q, moved.q) < 1e-3f, "after a pause the head is taken at once");
    f.clear();
    settle();
    check(degrees(f.locate(t + kFrame, moved, kTuning).q, moved.q) > 1, "the same 5 degrees in flight are smoothed");
}

void recentre() {
    HeadFilter f;
    for (int i = 1; i <= 90; ++i) f.locate(i * kFrame, head(0), kTuning);
    const Pose was = *f.find(88 * kFrame);
    f.restart_at(89 * kFrame);  // the event came after two frames of the new world had been asked for
    check(f.find(89 * kFrame) == nullptr && f.find(90 * kFrame) == nullptr, "a recentre drops the answers after it");
    check(f.find(88 * kFrame) && same(*f.find(88 * kFrame), was), "and keeps those before it");
    const Pose moved = head(5);
    check(degrees(f.locate(91 * kFrame, moved, kTuning).q, moved.q) < 1e-3f, "a small recentre is taken at once");
    check(degrees(f.locate(92 * kFrame, head(6), kTuning).q, head(6).q) > 0.1f, "and smoothed from there on");
    HeadFilter later;
    for (int i = 1; i <= 90; ++i) later.locate(i * kFrame, head(0), kTuning);
    later.restart_at(95 * kFrame);
    check(degrees(later.locate(91 * kFrame, head(1), kTuning).q, head(1).q) > 0.1f, "a recentre announced for later waits for its time");
    check(degrees(later.locate(95 * kFrame, moved, kTuning).q, moved.q) < 1e-3f, "and is taken at it");
    HeadFilter lost;
    for (int i = 1; i <= 90; ++i) lost.locate(i * kFrame, head(0), kTuning);
    lost.lost_at(91 * kFrame);
    check(lost.find(90 * kFrame) != nullptr, "a lost head keeps the answers given");
    check(degrees(lost.locate(92 * kFrame, moved, kTuning).q, moved.q) < 1e-3f, "after a lost head the next one is taken at once");
}

// The ring of answers once it has gone round, and a restart in that state.
void many_answers() {
    HeadFilter f;
    const int n = static_cast<int>(HeadFilter::kKept) + 100;
    for (int i = 1; i <= n; ++i) f.locate(i * kFrame, head(i * 0.01), kTuning);
    check(f.find(100 * kFrame) == nullptr && f.find(101 * kFrame) != nullptr, "the oldest answers go first");
    f.restart_at((n - 9) * kFrame);
    check(f.find((n - 9) * kFrame) == nullptr && f.find((n - 10) * kFrame) != nullptr, "a restart in a full ring");
    for (int i = n + 1; i <= n + 11; ++i) f.locate(i * kFrame, head(0), kTuning);
    check(f.find(101 * kFrame) == nullptr && f.find(102 * kFrame) != nullptr, "and still the oldest go first");
}

// DCS asks a time twice, frame generation asks for times after it and between: the runtime's own answer has changed by then.
void repeated_and_out_of_order() {
    HeadFilter plain, mixed;
    std::mt19937 random(1);
    std::normal_distribution<double> noise(0, 0.02);
    bool repeated = true;
    double worst = 0, raw_step = 0, filtered_step = 0;
    Pose last{};
    for (int i = 1; i <= 900; ++i) {
        const std::int64_t t = i * 2 * kFrame;
        const auto raw = [&](std::int64_t at) { Pose p = tremor(static_cast<double>(at) * 1e-9); return p * head(noise(random), 0, {}); };
        const Pose first = mixed.locate(t, raw(t), kTuning);
        // Ahead of the image, past the next one's time; then the present, behind; then the image again.
        mixed.locate(t + kFrame * 3 / 2, raw(t + kFrame * 3 / 2), kTuning);
        mixed.locate(t + kFrame * 5 / 2, raw(t + kFrame * 5 / 2), kTuning);
        mixed.locate(t - kFrame * 3 / 2, raw(t - kFrame * 3 / 2), kTuning);
        repeated = repeated && same(mixed.locate(t, raw(t), kTuning), first);
        plain.locate(t, tremor(static_cast<double>(t) * 1e-9), kTuning);
        if (i > 90) {
            worst = std::max<double>(worst, degrees(first.q, head(0).q));
            const Pose now = tremor(static_cast<double>(t) * 1e-9), was = tremor(static_cast<double>(t - 2 * kFrame) * 1e-9);
            raw_step += std::pow(degrees(now.q, was.q), 2);
            filtered_step += std::pow(degrees(first.q, last.q), 2);
        }
        last = first;
    }
    check(repeated, "a display time asked again gets the same head");
    check(worst < 0.05, "times out of order: the tremor of 0.1 degrees stays below 0.05", worst);
    check(std::sqrt(raw_step / filtered_step) > 3, "and the image moves at least 3 times less from frame to frame", std::sqrt(raw_step / filtered_step));

    // An older time does not move the later ones: the same flight with and without questions about the past.
    HeadFilter with, without;
    bool unmoved = true;
    for (int i = 1; i <= 200; ++i) {
        const std::int64_t t = i * kFrame;
        const Pose in = head(20 * std::sin(i * 0.05));
        const Pose a = with.locate(t, in, kTuning), b = without.locate(t, in, kTuning);
        unmoved = unmoved && same(a, b);
        with.locate(t - kFrame / 3, head(20 * std::sin(i * 0.05) + 3), kTuning);
        with.locate(t - 5 * kFrame - 7, head(-10), kTuning);
        unmoved = unmoved && same(*with.find(t), a);
    }
    check(unmoved, "questions about older times never move the later ones");

    // One question far ahead does not stop the filter until that time comes.
    HeadFilter outlier;
    for (int i = 1; i <= 90; ++i) outlier.locate(i * kFrame, tremor(i / 90.0), kTuning);
    outlier.locate(10'000'000'000, head(0), kTuning);
    double sum = 0;
    for (int i = 91; i <= 500; ++i) sum += std::pow(degrees(outlier.locate(i * kFrame, tremor(i / 90.0), kTuning).q, head(0).q), 2);
    check(std::sqrt(sum / 410) < 0.025, "one question ten seconds ahead changes nothing", std::sqrt(sum / 410));
}

void position_off() {
    HeadFilter f;
    Tuning t;
    t.position_enabled = false;
    Pose in, out;
    for (int i = 1; i < 50; ++i) out = f.locate(i * kFrame, in = tremor(i / 90.0), t);
    check(out.p.x == in.p.x && degrees(out.q, in.q) > 0.01f, "PosEnabled=0 leaves the position alone, not the rotation");
}

void unusable_poses() {
    Pose p = head(0);
    check(usable(p), "a pose is usable");
    p.p.y = std::nanf("");
    check(!usable(p), "a pose with no number is not");
    check(!usable(Pose{{0, 0, 0, 0}, {}}), "a pose without a rotation is not");
}

void settings() {
    const Settings none = parse_settings("");
    check(!none.enabled && none.problems.empty(), "no file: off, nothing to say");
    check(none.tuning.rotation.min_cutoff == 1.0f && none.tuning.rotation.beta == 2.0f && none.tuning.position_enabled &&
        none.tuning.position.min_cutoff == 0.5f && none.tuning.position.beta == 20.0f && none.tuning.speed_cutoff == 1.0f, "the defaults");
    const Settings all = parse_settings("\xEF\xBB\xBF; written by the app\r\n[Other]\r\nEnabled=0\r\n[HeadSmoothing]\r\nEnabled=1\r\nRotMinCutoff = 0.7\r\nrotbeta=3\r\n"
        "PosEnabled=0\r\nPosMinCutoff=0.8\r\nPosBeta=15.5\r\nDCutoff=2\r\n[After]\r\nRotBeta=9\r\n");
    check(all.enabled && all.problems.empty() && all.tuning.rotation.min_cutoff == 0.7f && all.tuning.rotation.beta == 3.0f &&
        !all.tuning.position_enabled && all.tuning.position.min_cutoff == 0.8f && all.tuning.position.beta == 15.5f && all.tuning.speed_cutoff == 2.0f, "every key is read");
    const Settings bad = parse_settings("[HeadSmoothing]\nEnabled=1\nRotMinCutoff=-5\nRotBeta=1,5\nPosMinCutoff=nan\nPosBeta=1e9\nDCutoff=0\n");
    check(bad.tuning.rotation.min_cutoff == 0.05f && bad.tuning.position.beta == 200.0f && bad.tuning.speed_cutoff == 0.1f, "out of range: brought into it");
    check(bad.tuning.rotation.beta == 2.0f && bad.tuning.position.min_cutoff == 0.5f, "not a number: the default");
    check(bad.enabled && bad.problems.size() == 5, "each is reported", static_cast<double>(bad.problems.size()));
    check(!bad.problems.empty() && bad.problems[0] == "RotMinCutoff=-5 is out of range: 0.05 used", "with the key, what it said and what is used");
}

void keys() {
    Key k;
    check(parse_key("121:5", k) && k.vk == 121 && k.modifiers == 5, "a key with modifiers");
    check(parse_key("0:0", k) && k.vk == 0, "0:0 is no key");
    bool refused = true;
    for (const char* text : {"", "121", "121:", ":5", "300:1", "121:8", "-1:0", "0:4", "121:5x", "joy:044F:0402:3"}) refused = refused && !parse_key(text, k);
    check(refused, "anything else is refused");
}

}  // namespace

int main() {
    pose_arithmetic();
    tremor_is_reduced();
    fast_moves_keep_up();
    starts_over();
    recentre();
    many_answers();
    repeated_and_out_of_order();
    position_off();
    unusable_poses();
    settings();
    keys();
    std::printf(failures ? "%d failed\n" : "all passed\n", failures);
    return failures ? 1 : 0;
}
