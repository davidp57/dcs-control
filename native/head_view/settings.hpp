// HeadView.ini as the layer uses it: sections [Pivot] and [SnapView1] to [SnapView16], read whole from one text, so a file
// replaced by the app is never read half old and half new. A value out of its range is brought into it, one that is no
// number takes the default, and both are said in `problems` for the log. No Windows here, so any compiler tests it.
#pragma once

#include <array>
#include <charconv>
#include <cmath>
#include <cstdio>
#include <map>
#include <string>
#include <string_view>
#include <vector>

#include "head_view_state.hpp"

namespace head_view {

struct Settings {
    Views views;
    std::array<std::string, kSnapViews> names;
    std::vector<std::string> problems;
};

namespace ini {

inline std::string_view trim(std::string_view s) {
    const auto blank = [](char c) { return c == ' ' || c == '\t' || c == '\r'; };
    while (!s.empty() && blank(s.front())) s.remove_prefix(1);
    while (!s.empty() && blank(s.back())) s.remove_suffix(1);
    return s;
}
inline std::string lower(std::string_view s) {  // as Windows: the case of a name does not count
    std::string out(s);
    for (char& c : out)
        if (c >= 'A' && c <= 'Z') c = static_cast<char>(c + 32);
    return out;
}
// The sections by name, each with its keys; the first of two alike counts, as in GetPrivateProfileString.
using File = std::map<std::string, std::map<std::string, std::string>>;
inline File read(std::string_view text) {
    File file;
    if (text.substr(0, 3) == "\xEF\xBB\xBF") text.remove_prefix(3);
    std::map<std::string, std::string>* section{};
    while (!text.empty()) {
        const auto end = text.find('\n');
        const std::string_view line = trim(text.substr(0, end));
        text = end == std::string_view::npos ? std::string_view{} : text.substr(end + 1);
        if (line.empty() || line.front() == ';') continue;
        if (line.front() == '[') {
            const auto close = line.find(']');
            section = nullptr;
            if (close == std::string_view::npos) continue;
            const auto [found, added] = file.try_emplace(lower(trim(line.substr(1, close - 1))));
            if (added) section = &found->second;
            continue;
        }
        const auto equals = line.find('=');
        if (section && equals != std::string_view::npos) section->try_emplace(lower(trim(line.substr(0, equals))), trim(line.substr(equals + 1)));
    }
    return file;
}

}  // namespace ini

inline Settings parse_settings(std::string_view text) {
    Settings s;
    const ini::File file = ini::read(text);
    std::string section;
    const auto raw = [&](const char* key) -> std::string_view {
        const auto found = file.find(ini::lower(section));
        if (found == file.end()) return {};
        const auto value = found->second.find(ini::lower(key));
        return value == found->second.end() ? std::string_view{} : std::string_view(value->second);
    };
    const auto number = [&](const char* key, double fallback, double low, double high) {
        const std::string_view written = raw(key);
        if (written.empty()) return fallback;
        double v{};
        // from_chars: always a decimal point, whatever locale the game set.
        const auto [end, error] = std::from_chars(written.data(), written.data() + written.size(), v);
        const bool read = error == std::errc() && end == written.data() + written.size() && std::isfinite(v);
        if (read && v >= low && v <= high) return v;
        const double used = read ? std::clamp(v, low, high) : fallback;
        char line[240];
        std::snprintf(line, sizeof line, "[%s] %s=%.*s is %s: %g used", section.c_str(), key, static_cast<int>(std::min<std::size_t>(written.size(), 40)),
            written.data(), read ? "out of range" : "not a number the layer can use", used);
        s.problems.emplace_back(line);
        return used;
    };
    const auto flag = [&](const char* key, bool fallback) { return number(key, fallback ? 1 : 0, 0, 1) != 0; };

    section = "Pivot";
    PivotSettings& p = s.views.pivot;
    p.enabled = flag("Enabled", false);
    p.active_at_start = flag("ActiveAtStart", false);
    p.yaw = {number("YawMultiplier", 1.5, 1, 3), number("YawDeadzone", 8, 0, 180), number("YawMaxExtra", 120, 0, 180)};
    p.pitch = {number("PitchMultiplier", 1.5, 1, 3), number("PitchDeadzone", 8, 0, 90), number("PitchMaxExtra", 120, 0, 180)};
    p.ramp_seconds = number("RampSeconds", 0.35, 0, 2);
    p.smoothing = number("Smoothing", 0.2, 0, 1);
    p.apply_to_snap_views = flag("ApplyToSnapViews", false);

    for (int i = 0; i < kSnapViews; ++i) {
        section = "SnapView" + std::to_string(i + 1);
        SnapView& view = s.views.snaps[static_cast<std::size_t>(i)];
        view.defined = file.count(ini::lower(section)) != 0;
        if (!view.defined) continue;
        s.names[static_cast<std::size_t>(i)] = raw("Name");
        // In the file right is positive, as a pilot says it; in OpenXR left is.
        view.offset = {-number("Yaw", 0, -180, 180) * kDegree, number("Pitch", 0, -85, 85) * kDegree, number("RightCm", 0, -100, 100) / 100,
            number("UpCm", 0, -100, 100) / 100, number("ForwardCm", 0, -100, 100) / 100};
        view.seconds = number("TransitionSeconds", 0.18, 0, 2);
        view.hold = flag("Hold", false);
    }
    return s;
}

}  // namespace head_view
