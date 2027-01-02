// The turned head of each display time, kept until no image drawn from it can come back. Several images are on their way at
// once, and each has to be given back with its own turn. No OpenXR here, so any compiler tests it.
#pragma once

#include <array>
#include <cmath>
#include <cstdint>
#include <cstring>
#include <vector>

#include "head_view_state.hpp"

namespace head_view {

// XrPosef bit for bit: orientation x y z w, position x y z.
struct RawPose {
    std::array<float, 7> v{0, 0, 0, 1, 0, 0, 0};
    bool operator==(const RawPose& o) const { return std::memcmp(v.data(), o.v.data(), sizeof v) == 0; }
};
inline Pose pose_of(const RawPose& r) { return {{r.v[0], r.v[1], r.v[2], r.v[3]}, {r.v[4], r.v[5], r.v[6]}}; }
inline RawPose raw_of(const Pose& p) {
    const auto f = [](double d) { return static_cast<float>(d); };
    return {{f(p.q.x), f(p.q.y), f(p.q.z), f(p.q.w), f(p.p.x), f(p.p.y), f(p.p.z)}};
}

constexpr std::size_t kMostViews = 4;  // quad views

// The views as the layer gave them for one display time in one space, and as the runtime had given them.
struct Given {
    std::uint64_t space{};
    std::size_t count{};
    std::array<RawPose, kMostViews> turned, real;
    Pose local_in_space;
};

struct Record {
    std::int64_t time{};
    HeadState state;
    bool turned{};  // false: the real head is the answer
    Pose way;       // in LOCAL, from where things are to where the turned head makes them: turned head = way * real head
    bool stale{};   // from before a recentre: not an answer any more, but images drawn from it can still come
    std::array<Given, 2> given;
    std::size_t givens{};
};

// The same turn in another space, in which LOCAL is at `local`.
inline Pose in_space(const Pose& way, const Pose& local) { return local * way * inverse(local); }

class History {
public:
    static constexpr std::size_t kSize = 256;
    static constexpr std::int64_t kFarthest = 250'000'000;  // an image older than that is none of these

    bool empty() const { return records_.empty(); }
    void clear() { records_.clear(); next_ = 0; }
    const Record* find(std::int64_t time) const { return const_cast<History*>(this)->at(time); }
    const Record* newest() const {
        const Record* best{};
        for (const Record& r : records_)
            if (!best || r.time > best->time) best = &r;
        return best;
    }
    // The state a new time goes on from, and how long after it that time is: the newest time before it, whatever was asked
    // in between. Before all others: the oldest as it is.
    HeadState before(std::int64_t time, double& seconds) const {
        const Record *best{}, *oldest{};
        for (const Record& r : records_) {
            if (r.time <= time && (!best || r.time > best->time || (r.time == best->time && best->stale))) best = &r;
            if (!oldest || r.time < oldest->time) oldest = &r;
        }
        seconds = best ? static_cast<double>(time - best->time) * 1e-9 : 0.0;
        return best ? best->state : oldest ? oldest->state : HeadState{};
    }
    void add(const Record& record) {
        if (records_.size() < kSize) {
            records_.push_back(record);
            return;
        }
        records_[next_] = record;
        next_ = (next_ + 1) % kSize;
    }
    void gave(std::int64_t time, const Given& given) {
        Record* r = at(time);
        if (!r) return;
        for (std::size_t i = 0; i < r->givens; ++i)
            if (r->given[i].space == given.space) {
                r->given[i] = given;
                return;
            }
        if (r->givens < r->given.size()) r->given[r->givens++] = given;
    }
    void recentred(std::int64_t time) {
        for (Record& r : records_)
            if (r.time >= time) r.stale = true;
    }

    // The record an image was drawn from. Its views say it best: DCS hands back the poses it was given, and the time it
    // names can be another image's. A layer above may have moved the eyes a little, so nearly the same counts; then the
    // time decides, and the nearest one for views nobody here gave. Null: none is near.
    struct Drawn { const Record* record{}; const Given* given{}; };
    Drawn drawn_from(std::int64_t time, std::uint64_t space, const RawPose* poses, std::size_t count) const {
        Drawn best;
        double best_score{};
        for (const Record& r : records_)
            for (std::size_t g = 0; g < r.givens; ++g) {
                double score = 0;
                if (r.given[g].space != space || !alike(r.given[g], poses, count, score)) continue;
                if (r.time != time) score += 1;
                if (!best.record || score < best_score || (score == best_score && r.time > best.record->time)) {
                    best = {&r, &r.given[g]};
                    best_score = score;
                }
            }
        if (best.record) return best;
        for (const Record& r : records_) {
            const auto away = [time](const Record& x) { return x.time > time ? x.time - time : time - x.time; };
            if (away(r) <= kFarthest && (!best.record || away(r) < away(*best.record))) best.record = &r;
        }
        return best;
    }

private:
    Record* at(std::int64_t time) {
        for (Record& r : records_)
            if (r.time == time && !r.stale) return &r;
        return nullptr;
    }
    static bool alike(const Given& given, const RawPose* poses, std::size_t count, double& most) {
        if (count == 0 || count > given.count) return false;
        for (std::size_t i = 0; i < count; ++i) {
            const Pose a = pose_of(given.turned[i]), b = pose_of(poses[i]);
            const double dot = a.q.x * b.q.x + a.q.y * b.q.y + a.q.z * b.q.z + a.q.w * b.q.w;
            const double turn = length({a.q.x * dot - b.q.x, a.q.y * dot - b.q.y, a.q.z * dot - b.q.z}), place = length(a.p - b.p);
            if (!(turn <= 1e-5) || !(place <= 0.02)) return false;  // also for a pose that is no number
            most = std::max({most, turn, place});
        }
        return true;
    }

    std::vector<Record> records_;
    std::size_t next_{};
};

}  // namespace head_view
