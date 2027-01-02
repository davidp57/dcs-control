// HeadSmoothing.ini as the layer uses it: section [HeadSmoothing], read whole from one text, so a file replaced by the
// app is never read half old and half new. A value out of its range is brought into it, one that is no number takes the
// default, and both are said in `problems` for the log. No Windows here, so any compiler tests it.
#pragma once

#include <charconv>
#include <cmath>
#include <cstdio>
#include <string>
#include <string_view>
#include <vector>

#include "one_euro.hpp"

namespace head_smoothing {

struct Settings {
    bool enabled{};
    Tuning tuning;
    std::vector<std::string> problems;
};

namespace ini {

inline std::string_view trim(std::string_view s) {
    const auto blank = [](char c) { return c == ' ' || c == '\t' || c == '\r'; };
    while (!s.empty() && blank(s.front())) s.remove_prefix(1);
    while (!s.empty() && blank(s.back())) s.remove_suffix(1);
    return s;
}
inline bool same(std::string_view a, std::string_view b) {  // as Windows: the case of a name does not count
    const auto lower = [](char c) { return c >= 'A' && c <= 'Z' ? static_cast<char>(c + 32) : c; };
    if (a.size() != b.size()) return false;
    for (std::size_t i = 0; i < a.size(); ++i)
        if (lower(a[i]) != lower(b[i])) return false;
    return true;
}
// The first value of the key in the section, as GetPrivateProfileString takes it; empty when there is none.
inline std::string_view value(std::string_view text, std::string_view section, std::string_view key) {
    if (text.substr(0, 3) == "\xEF\xBB\xBF") text.remove_prefix(3);
    bool inside = false;
    while (!text.empty()) {
        const auto end = text.find('\n');
        const std::string_view line = trim(text.substr(0, end));
        text = end == std::string_view::npos ? std::string_view{} : text.substr(end + 1);
        if (line.empty() || line.front() == ';') continue;
        if (line.front() == '[') {
            const auto close = line.find(']');
            inside = close != std::string_view::npos && same(trim(line.substr(1, close - 1)), section);
            continue;
        }
        const auto equals = line.find('=');
        if (inside && equals != std::string_view::npos && same(trim(line.substr(0, equals)), key)) return trim(line.substr(equals + 1));
    }
    return {};
}

}  // namespace ini

// The ranges are wide enough to feel a setting go wrong, and never so wide that the view freezes or is a no-op by accident.
inline Settings parse_settings(std::string_view text) {
    Settings s;
    const auto number = [&](const char* key, float fallback, float low, float high) {
        const std::string_view raw = ini::value(text, "HeadSmoothing", key);
        if (raw.empty()) return fallback;
        float v{};
        // from_chars: always a decimal point, whatever locale the game set.
        const auto [end, error] = std::from_chars(raw.data(), raw.data() + raw.size(), v);
        const bool whole = end == raw.data() + raw.size();
        const bool read = error == std::errc() && whole && std::isfinite(v);
        if (read && v >= low && v <= high) return v;
        const float used = read ? std::clamp(v, low, high) : fallback;
        char line[200];
        std::snprintf(line, sizeof line, "%s=%.*s is %s: %g used", key, static_cast<int>(std::min<std::size_t>(raw.size(), 40)), raw.data(),
            read ? "out of range" : "not a number the layer can use", static_cast<double>(used));
        s.problems.emplace_back(line);
        return used;
    };
    s.enabled = number("Enabled", 0, 0, 1) != 0;
    Tuning& t = s.tuning;
    t.rotation.min_cutoff = number("RotMinCutoff", t.rotation.min_cutoff, 0.05f, 20.0f);
    t.rotation.beta = number("RotBeta", t.rotation.beta, 0.0f, 50.0f);
    t.position_enabled = number("PosEnabled", 1, 0, 1) != 0;
    t.position.min_cutoff = number("PosMinCutoff", t.position.min_cutoff, 0.05f, 20.0f);
    t.position.beta = number("PosBeta", t.position.beta, 0.0f, 200.0f);
    t.speed_cutoff = number("DCutoff", t.speed_cutoff, 0.1f, 20.0f);
    return s;
}

// DCSVR_SMOOTH_HOTKEY, "virtual-key:modifiers" in decimal (Ctrl 1, Alt 2, Shift 4) as the app's other keys; 0:0 is none.
struct Key { int vk{}, modifiers{}; };
inline bool parse_key(std::string_view text, Key& key) {
    const auto colon = text.find(':');
    if (colon == std::string_view::npos) return false;
    Key read;
    const auto part = [](std::string_view digits, int most, int& out) {
        const auto [end, error] = std::from_chars(digits.data(), digits.data() + digits.size(), out);
        return error == std::errc() && end == digits.data() + digits.size() && out >= 0 && out <= most;
    };
    if (!part(text.substr(0, colon), 0xFE, read.vk) || !part(text.substr(colon + 1), 7, read.modifiers)) return false;
    if (read.vk == 0 && read.modifiers != 0) return false;
    key = read;
    return true;
}

}  // namespace head_smoothing
