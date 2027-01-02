// Head smoothing: an OpenXR API layer that gives everything above it a head without its small tremor. What DCS fixes to
// the head (the helmet symbology) then stops shaking. It sits right above the runtime (and the eye-tracker bridge), below
// frame generation, so every layer and DCS see the same head. docs/HEAD_SMOOTHING.md.
//
// For each display time the head is filtered once (head_filter.hpp) and every answer about it is made from that one:
// the eyes' views, the VIEW space in any base and anything in a VIEW base. What is fixed to the head itself stays as the
// runtime gives it: the eyes in the head, and the gaze relative to the head.
//
// xrEndFrame is not touched, on purpose: DCS submits its images at the filtered poses it drew them with, and the runtime
// corrects from those to the real head. Declaring the real pose instead takes that correction away: the whole image then
// trails the head (flown in dcs-hmd-smoothing: nausea at once).
#include <windows.h>
#include <psapi.h>
#include <share.h>

#include <algorithm>
#include <array>
#include <atomic>
#include <cstdarg>
#include <cstdio>
#include <cstring>
#include <mutex>
#include <optional>
#include <string>
#include <type_traits>
#include <unordered_map>
#include <unordered_set>
#include <vector>

#include <openxr/openxr.h>
#include <openxr/openxr_loader_negotiation.h>

#include "../pupil_shift/dcsvr_keys.h"
#include "../pupil_shift/dcsvr_flight_press.h"
#include "../pupil_shift/settings_io.hpp"
#include "head_filter.hpp"
#include "settings.hpp"

namespace {

using namespace head_smoothing;
namespace io = pupil_shift::io;  // the log queue, the worker thread and the file check's rhythm: the same as pupil shift's

constexpr const char* layer_name = "XR_APILAYER_DCSVR_head_smoothing";
constexpr const char* gaze_profile = "/interaction_profiles/ext/eye_gaze_interaction";
constexpr std::size_t kMostViews = 8;

struct Next {
    PFN_xrGetInstanceProcAddr get{};
    PFN_xrDestroyInstance destroy_instance{};
    PFN_xrCreateSession create_session{};
    PFN_xrDestroySession destroy_session{};
    PFN_xrCreateReferenceSpace create_reference_space{};
    PFN_xrCreateActionSpace create_action_space{};
    PFN_xrDestroySpace destroy_space{};
    PFN_xrSuggestInteractionProfileBindings suggest_bindings{};
    PFN_xrStringToPath string_to_path{};
    PFN_xrPollEvent poll_event{};
    PFN_xrLocateViews locate_views{};
    PFN_xrLocateSpace locate_space{};
    PFN_xrLocateSpaces locate_spaces{};
    PFN_xrCreateAction create_action{};
    PFN_xrLocateHandJointsEXT locate_hand_joints{};
    PFN_xrLocateSpaces locate_spaces_khr{};  // the same function under its extension's name
} next;

std::wstring module_dir;

// ---- The log: lines are queued and written by the worker, so no frame waits for the file ------------------------------
FILE* log_file{};
io::LogQueue log_queue;
io::Worker worker;
std::atomic<bool> log_async{};
void log(const char* format, ...) {
    if (!log_file) return;
    SYSTEMTIME t;
    GetLocalTime(&t);
    char line[600];
    const int head = std::snprintf(line, sizeof line, "%02u:%02u:%02u.%03u ", t.wHour, t.wMinute, t.wSecond, t.wMilliseconds);
    va_list args;
    va_start(args, format);
    std::vsnprintf(line + head, sizeof line - head, format, args);
    va_end(args);
    if (!log_queue.log_line(std::string(line) + "\n", log_file, log_async.load(std::memory_order_acquire))) worker.wake();
}
// HeadSmoothing.log, or HeadSmoothing.<pid>.log while an earlier DCS that has not ended yet holds it. Those of earlier
// sessions go: deleting one a running DCS holds fails, and it stays.
void open_log() {
    const std::wstring own = module_dir + L"HeadSmoothing.log";
    log_file = _wfsopen(own.c_str(), L"w", _SH_DENYWR);
    WIN32_FIND_DATAW found;
    const HANDLE search = FindFirstFileW((module_dir + L"HeadSmoothing.*.log").c_str(), &found);
    if (search != INVALID_HANDLE_VALUE) {
        do {
            const std::wstring name = found.cFileName;  // "HeadSmoothing.<digits>.log" only
            constexpr std::size_t before = 14, after = 4;
            if (name.size() > before + after && name.substr(before, name.size() - before - after).find_first_not_of(L"0123456789") == std::wstring::npos)
                DeleteFileW((module_dir + name).c_str());
        } while (FindNextFileW(search, &found));
        FindClose(search);
    }
    if (!log_file) log_file = _wfsopen((module_dir + L"HeadSmoothing." + std::to_wstring(GetCurrentProcessId()) + L".log").c_str(), L"w", _SH_DENYWR);
}

// ---- State, under the mutex. No call to the layer below is made while it is held --------------------------------------
std::mutex mutex;
int live_instances{};
XrSession session{};
XrSpace head_space{}, local_space{};                 // the layer's own VIEW and LOCAL, unknown to the layers above
std::unordered_map<XrSpace, Pose> view_spaces;       // theirs, with the offset each was made with
struct ActionSpace { XrAction action{}; bool any{}, eyes{}; };  // made for no one input in particular, or for the eyes'
std::unordered_map<XrSpace, ActionSpace> action_spaces;
std::unordered_set<XrAction> gaze_actions, other_actions;  // suggested for the OpenXR eye gaze; for a controller
HeadFilter filter;
Settings settings;
Key key;
XrPath eyes_path{};
bool key_off{}, key_down{};
ULONGLONG key_at{}, off_since{};
struct Window {  // one line in the log now and then
    ULONGLONG since{};
    unsigned times{};
    float degrees{}, millimetres{};
    std::uint64_t starts{};
} window;

bool smoothing_on() { return settings.enabled && !key_off; }

// Beep() blocks: on a thread of its own, which holds this DLL until it ends.
void beep(DWORD tone) {
    HMODULE self{};
    if (!GetModuleHandleExW(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS, reinterpret_cast<LPCWSTR>(&beep), &self)) return;
    const auto sound = [](LPVOID parameter) -> DWORD {
        Beep(static_cast<DWORD>(reinterpret_cast<std::uintptr_t>(parameter)), 80);
        HMODULE module{};
        GetModuleHandleExW(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS | GET_MODULE_HANDLE_EX_FLAG_UNCHANGED_REFCOUNT, reinterpret_cast<LPCWSTR>(&beep), &module);
        FreeLibraryAndExitThread(module, 0);
    };
    if (const HANDLE thread = CreateThread(nullptr, 0, sound, reinterpret_cast<LPVOID>(static_cast<std::uintptr_t>(tone)), 0, nullptr)) CloseHandle(thread);
    else FreeLibrary(self);
}

// After any change of the settings or the key. On: nothing is continued from before. Off: the display times already
// answered keep their answer for the frames in flight (head_at), new ones get the runtime's.
void switched_locked(bool was) {
    if (smoothing_on() == was) return;
    if (was) off_since = GetTickCount64();
    else filter.clear();
    window = {GetTickCount64(), 0, 0, 0, filter.starts()};
}

// ---- HeadSmoothing.ini: read on the worker when a frame asks and its write time changed, taken by a later frame -------
std::mutex pending_mutex;
std::optional<Settings> pending;
FILETIME read_time{};  // the worker's (and the instance creation's, before there is one)
std::atomic<unsigned> checks_wanted{}, checks_done{};
io::CheckSchedule check_schedule;

// The file's text and its write time through one handle, so they belong together. False: missing, or held by its writer.
bool read_ini(std::string& text, FILETIME& time) {
    const HANDLE file = CreateFileW((module_dir + L"HeadSmoothing.ini").c_str(), GENERIC_READ,
        FILE_SHARE_READ | FILE_SHARE_DELETE, nullptr, OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, nullptr);
    if (file == INVALID_HANDLE_VALUE) return false;
    text.assign(64 * 1024, '\0');
    DWORD size{};
    const bool read = GetFileTime(file, nullptr, nullptr, &time) && ReadFile(file, text.data(), static_cast<DWORD>(text.size()), &size, nullptr);
    CloseHandle(file);
    text.resize(read ? size : 0);
    return read;
}
void check_ini() {
    WIN32_FILE_ATTRIBUTE_DATA data{};
    if (!GetFileAttributesExW((module_dir + L"HeadSmoothing.ini").c_str(), GetFileExInfoStandard, &data) ||
        CompareFileTime(&data.ftLastWriteTime, &read_time) == 0) return;
    std::string text;
    FILETIME time{};
    if (!read_ini(text, time)) return;  // asked again at the next check
    read_time = time;
    std::lock_guard lock(pending_mutex);
    pending = parse_settings(text);
}
void apply_settings_locked(Settings&& s) {
    const bool was = smoothing_on();
    // Switched on again in the settings: the key's "off" goes, or it would stay off though the app just switched it on.
    if (s.enabled && !settings.enabled) key_off = false;
    settings = std::move(s);
    const Tuning& t = settings.tuning;
    log("settings: Enabled=%d RotMinCutoff=%.3g RotBeta=%.3g PosEnabled=%d PosMinCutoff=%.3g PosBeta=%.3g DCutoff=%.3g%s", settings.enabled ? 1 : 0,
        static_cast<double>(t.rotation.min_cutoff), static_cast<double>(t.rotation.beta), t.position_enabled ? 1 : 0,
        static_cast<double>(t.position.min_cutoff), static_cast<double>(t.position.beta), static_cast<double>(t.speed_cutoff),
        settings.enabled && key_off ? " (switched off by its key)" : "");
    for (const std::string& problem : settings.problems) log("settings: %s", problem.c_str());
    switched_locked(was);
}

void worker_round() {
    const unsigned wanted = checks_wanted.load(std::memory_order_acquire);
    if (wanted != checks_done.load(std::memory_order_relaxed)) {
        check_ini();
        checks_done.store(wanted, std::memory_order_release);
    }
    log_queue.write(log_file);
}
void worker_last() { log_queue.write(log_file); }
void start_worker() {
    HMODULE self{};
    if (worker.running() || !GetModuleHandleExW(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS, reinterpret_cast<LPCWSTR>(&worker_round), &self)) return;
    if (worker.start(&worker_round, &worker_last, self, THREAD_PRIORITY_BELOW_NORMAL, io::kIdleMs)) {
        log_async.store(true, std::memory_order_release);
        return;
    }
    FreeLibrary(self);
    log("the worker thread could not start: HeadSmoothing.ini is not read again in flight");
}
// Never waits: the last xrDestroyInstance can run under the loader lock (io::Worker).
void stop_worker() {
    if (!worker.running()) return;
    log_async.store(false, std::memory_order_release);
    worker.stop();
    log_queue.try_write(log_file, std::chrono::milliseconds(100));
}

// The key's presses by a combination of the app's reader, beside the keyboard.
dcsvr_flight_keys::Press handed_press;

// Each xrLocateViews: the settings the worker read, the next check, the key.
void poll_locked() {
    {
        std::unique_lock lock(pending_mutex, std::try_to_lock);
        if (lock.owns_lock() && pending) {
            apply_settings_locked(std::move(*pending));
            pending.reset();
        }
    }
    static const double to_ns = [] { LARGE_INTEGER f{}; QueryPerformanceFrequency(&f); return 1e9 / static_cast<double>(f.QuadPart > 0 ? f.QuadPart : 1); }();
    LARGE_INTEGER now{};
    QueryPerformanceCounter(&now);
    if (check_schedule.due(static_cast<std::int64_t>(static_cast<double>(now.QuadPart) * to_ns)) && worker.running()) {
        checks_wanted.fetch_add(1, std::memory_order_release);
        worker.wake();
    }
    // The key only while the feature is on in the settings, as pupil shift's; the press itself counts, at most once in 300 ms.
    const bool handed = handed_press.Take(key.vk != 0 && settings.enabled, dcsvr_flight_keys::kSmoothing);
    if (key.vk == 0 || !settings.enabled) { key_down = false; return; }
    const bool held = dcsvr_keys::KeyDown(key.vk);
    const ULONGLONG ms = GetTickCount64();
    const bool pressed = held && !key_down && dcsvr_keys::Match(dcsvr_keys::ReadModifiers(dcsvr_keys::KeyDown), key.modifiers) &&
        dcsvr_keys::ForDcs(key.modifiers, dcsvr_keys::DcsInFront);
    if ((pressed || handed) && ms - key_at >= 300) {
        key_at = ms;
        const bool was = smoothing_on();
        key_off = !key_off;
        switched_locked(was);
        log("key: smoothing %s", key_off ? "OFF" : "ON");
        beep(key_off ? 500 : 1000);
        handed_press.Switched(key_off ? dcsvr_flight_keys::kOff : dcsvr_flight_keys::kOn);
    }
    handed_press.Tell(key_off ? dcsvr_flight_keys::kOff : dcsvr_flight_keys::kOn);
    key_down = held;
}

// ---- Poses ------------------------------------------------------------------------------------------------------------
Pose from_xr(const XrPosef& p) { return {{p.orientation.x, p.orientation.y, p.orientation.z, p.orientation.w}, {p.position.x, p.position.y, p.position.z}}; }
XrPosef to_xr(const Pose& p) { return {{p.q.x, p.q.y, p.q.z, p.q.w}, {p.p.x, p.p.y, p.p.z}}; }

constexpr XrSpaceLocationFlags kLocated = XR_SPACE_LOCATION_ORIENTATION_VALID_BIT | XR_SPACE_LOCATION_POSITION_VALID_BIT;
constexpr XrViewStateFlags kViewed = XR_VIEW_STATE_ORIENTATION_VALID_BIT | XR_VIEW_STATE_POSITION_VALID_BIT;

// The runtime's own answer.
bool real_pose(XrSpace space, XrSpace base, XrTime time, Pose& out) {
    XrSpaceLocation location{XR_TYPE_SPACE_LOCATION};
    if (XR_FAILED(next.locate_space(space, base, time, &location)) || (location.locationFlags & kLocated) != kLocated) return false;
    out = from_xr(location.pose);
    return usable(out);
}

void note_locked(const Pose& raw, const Pose& filtered) {
    ++window.times;
    window.degrees = (std::max)(window.degrees, angle_between(normalized(raw.q), filtered.q) * 57.29578f);
    window.millimetres = (std::max)(window.millimetres, length(raw.p - filtered.p) * 1000.0f);
    const ULONGLONG now = GetTickCount64();
    if (now - window.since < 60'000) return;
    log("smoothing: %u display times in %.0f s, started over %llu times, at most %.2f degrees and %.1f mm from the real head", window.times,
        static_cast<double>(now - window.since) / 1000, static_cast<unsigned long long>(filter.starts() - window.starts),
        static_cast<double>(window.degrees), static_cast<double>(window.millimetres));
    window = {now, 0, 0, 0, filter.starts()};
}

// The one filtered head of a display time, in LOCAL. False: nothing is to be changed (off, or the runtime has no head).
bool head_at(XrTime time, Pose& out) {
    XrSession asked{};
    XrSpace head{}, local{};
    {
        std::lock_guard lock(mutex);
        if (session == XR_NULL_HANDLE) return false;
        if (!smoothing_on()) {
            if (filter.empty()) return false;
            if (GetTickCount64() - off_since > 1000) {  // no frame of before is in flight any more
                filter.clear();
                return false;
            }
        }
        if (const Pose* known = filter.find(time)) {
            out = *known;
            return true;
        }
        if (!smoothing_on()) return false;
        asked = session;
        head = head_space;
        local = local_space;
    }
    Pose raw;
    const bool real = real_pose(head, local, time, raw);
    std::lock_guard lock(mutex);
    if (session != asked) return false;
    if (!real) {
        filter.lost_at(time);
        return false;
    }
    // Another thread may have asked for the same time meanwhile: both get the first one's answer.
    const bool first = !filter.find(time);
    out = filter.locate(time, raw, settings.tuning);
    if (first) note_locked(raw, out);
    return true;
}

// What a space is to the head: the layers' VIEW spaces and the eye gaze move with it, everything else does not.
struct Tie { enum Kind { none, view, gaze } kind{none}; Pose offset; };
Tie tie_locked(XrSpace space) {
    if (const auto v = view_spaces.find(space); v != view_spaces.end()) return {Tie::view, v->second};
    // One action can serve the eyes and a controller: such a space is the eyes' only when it was made for them.
    if (const auto a = action_spaces.find(space); a != action_spaces.end() && gaze_actions.count(a->second.action) &&
        (a->second.eyes || (a->second.any && !other_actions.count(a->second.action)))) return {Tie::gaze, {}};
    return {};
}
// Where something tied to the head is in it, as the runtime says: filtering never changes this.
bool in_head(const Tie& tie, XrSpace space, XrSpace head, XrTime time, Pose& out) {
    if (tie.kind == Tie::view) { out = tie.offset; return true; }
    return real_pose(space, head, time, out);
}

// One answer of xrLocateSpace(s), made from the filtered head when exactly one side moves with the head.
void filter_location(XrSpace space, XrSpace base, XrTime time, XrSpaceLocationFlags flags, XrPosef& pose) {
    Tie tie, base_tie;
    XrSpace own_head{}, own_local{};
    {
        std::lock_guard lock(mutex);
        if (session == XR_NULL_HANDLE) return;
        tie = tie_locked(space);
        base_tie = tie_locked(base);
        own_head = head_space;
        own_local = local_space;
    }
    if ((tie.kind == Tie::none) == (base_tie.kind == Tie::none)) return;
    Pose head, tied, other;
    // Asked also when this answer is not valid: a lost head has to be known, or the filter would glide from before the loss.
    if (!head_at(time, head) || (flags & kLocated) != kLocated) return;
    if (tie.kind != Tie::none) {
        if (in_head(tie, space, own_head, time, tied) && real_pose(own_local, base, time, other)) pose = to_xr(other * head * tied);
    } else {
        if (in_head(base_tie, base, own_head, time, tied) && real_pose(space, own_local, time, other)) pose = to_xr(inverse(head * tied) * other);
    }
}

// ---- The functions the layer answers ----------------------------------------------------------------------------------
XRAPI_ATTR XrResult XRAPI_CALL hook_LocateViews(XrSession asked, const XrViewLocateInfo* info, XrViewState* state, std::uint32_t capacity,
    std::uint32_t* count, XrView* views) {
    XrSpace head{}, local{};
    bool tied{}, ours{};
    {
        std::lock_guard lock(mutex);
        poll_locked();
        ours = session != XR_NULL_HANDLE && asked == session;
        head = head_space;
        local = local_space;
        tied = info && tie_locked(info->space).kind != Tie::none;
    }
    const XrResult result = next.locate_views(asked, info, state, capacity, count, views);
    // Relative to the head the eyes are where they are, filtered or not.
    if (XR_FAILED(result) || !ours || tied || capacity == 0 || !views || *count > kMostViews) return result;
    Pose filtered, base;
    if (!head_at(info->displayTime, filtered) || (state->viewStateFlags & kViewed) != kViewed ||  // lost: as in filter_location
        !real_pose(local, info->space, info->displayTime, base)) return result;
    // The eyes in the head, asked for as such: taken from two answers in `info->space` they would carry the difference
    // between the runtime's two predictions, which is as large as the tremor.
    XrViewLocateInfo in_head_info = *info;
    in_head_info.space = head;
    XrViewState in_head_state{XR_TYPE_VIEW_STATE};
    std::array<XrView, kMostViews> in_head_views;
    in_head_views.fill({XR_TYPE_VIEW});
    std::uint32_t in_head_count{};
    if (XR_FAILED(next.locate_views(asked, &in_head_info, &in_head_state, static_cast<std::uint32_t>(in_head_views.size()), &in_head_count, in_head_views.data())) ||
        in_head_count != *count || (in_head_state.viewStateFlags & kViewed) != kViewed) return result;
    for (std::uint32_t i = 0; i < in_head_count; ++i) views[i].pose = to_xr(base * filtered * from_xr(in_head_views[i].pose));
    return result;
}

XRAPI_ATTR XrResult XRAPI_CALL hook_LocateSpace(XrSpace space, XrSpace base, XrTime time, XrSpaceLocation* location) {
    const XrResult result = next.locate_space(space, base, time, location);
    if (XR_SUCCEEDED(result)) filter_location(space, base, time, location->locationFlags, location->pose);
    return result;
}

XrResult locate_spaces(PFN_xrLocateSpaces below, XrSession asked, const XrSpacesLocateInfo* info, XrSpaceLocations* out) {
    const XrResult result = below(asked, info, out);
    if (XR_SUCCEEDED(result))
        for (std::uint32_t i = 0; i < (std::min)(info->spaceCount, out->locationCount); ++i)
            filter_location(info->spaces[i], info->baseSpace, info->time, out->locations[i].locationFlags, out->locations[i].pose);
    return result;
}
XRAPI_ATTR XrResult XRAPI_CALL hook_LocateSpaces(XrSession asked, const XrSpacesLocateInfo* info, XrSpaceLocations* out) {
    return locate_spaces(next.locate_spaces, asked, info, out);
}
XRAPI_ATTR XrResult XRAPI_CALL hook_LocateSpacesKHR(XrSession asked, const XrSpacesLocateInfo* info, XrSpaceLocations* out) {
    return locate_spaces(next.locate_spaces_khr, asked, info, out);
}

// Hands the runtime itself tracks, asked for relative to the head: from the real head to the filtered one.
XRAPI_ATTR XrResult XRAPI_CALL hook_LocateHandJointsEXT(XrHandTrackerEXT tracker, const XrHandJointsLocateInfoEXT* info, XrHandJointLocationsEXT* out) {
    const XrResult result = next.locate_hand_joints(tracker, info, out);
    if (XR_FAILED(result) || !out->isActive) return result;
    Tie tie;
    XrSpace own_head{}, own_local{};
    {
        std::lock_guard lock(mutex);
        if (session == XR_NULL_HANDLE) return result;
        tie = tie_locked(info->baseSpace);
        own_head = head_space;
        own_local = local_space;
    }
    Pose head, tied, real;
    if (tie.kind == Tie::none || !head_at(info->time, head) || !in_head(tie, info->baseSpace, own_head, info->time, tied) ||
        !real_pose(info->baseSpace, own_local, info->time, real)) return result;
    const Pose moved = inverse(head * tied) * real;
    for (std::uint32_t i = 0; i < out->jointCount; ++i)
        if ((out->jointLocations[i].locationFlags & kLocated) == kLocated) out->jointLocations[i].pose = to_xr(moved * from_xr(out->jointLocations[i].pose));
    return result;
}

XRAPI_ATTR XrResult XRAPI_CALL hook_PollEvent(XrInstance instance, XrEventDataBuffer* event) {
    const XrResult result = next.poll_event(instance, event);
    if (result == XR_SUCCESS && event->type == XR_TYPE_EVENT_DATA_REFERENCE_SPACE_CHANGE_PENDING) {
        XrEventDataReferenceSpaceChangePending change;
        std::memcpy(&change, event, sizeof change);
        std::lock_guard lock(mutex);
        if (session != XR_NULL_HANDLE && change.session == session) {
            filter.restart_at(change.changeTime);
            log("recentred: the filter starts over");
        }
    }
    return result;
}

XRAPI_ATTR XrResult XRAPI_CALL hook_CreateReferenceSpace(XrSession asked, const XrReferenceSpaceCreateInfo* info, XrSpace* space) {
    const XrResult result = next.create_reference_space(asked, info, space);
    if (XR_SUCCEEDED(result)) {
        std::lock_guard lock(mutex);
        action_spaces.erase(*space);  // a handle the runtime uses again
        view_spaces.erase(*space);
        if (asked == session && info->referenceSpaceType == XR_REFERENCE_SPACE_TYPE_VIEW) view_spaces[*space] = from_xr(info->poseInReferenceSpace);
    }
    return result;
}
XRAPI_ATTR XrResult XRAPI_CALL hook_CreateAction(XrActionSet set, const XrActionCreateInfo* info, XrAction* action) {
    const XrResult result = next.create_action(set, info, action);
    if (XR_SUCCEEDED(result)) {  // a handle the runtime uses again says nothing about the new action
        std::lock_guard lock(mutex);
        gaze_actions.erase(*action);
        other_actions.erase(*action);
    }
    return result;
}
XRAPI_ATTR XrResult XRAPI_CALL hook_CreateActionSpace(XrSession asked, const XrActionSpaceCreateInfo* info, XrSpace* space) {
    const XrResult result = next.create_action_space(asked, info, space);
    if (XR_SUCCEEDED(result)) {
        std::lock_guard lock(mutex);
        view_spaces.erase(*space);
        if (asked == session) action_spaces[*space] = {info->action, info->subactionPath == XR_NULL_PATH, eyes_path != XR_NULL_PATH && info->subactionPath == eyes_path};
    }
    return result;
}
XRAPI_ATTR XrResult XRAPI_CALL hook_DestroySpace(XrSpace space) {
    {
        std::lock_guard lock(mutex);
        view_spaces.erase(space);
        action_spaces.erase(space);
    }
    return next.destroy_space(space);
}
XRAPI_ATTR XrResult XRAPI_CALL hook_SuggestInteractionProfileBindings(XrInstance instance, const XrInteractionProfileSuggestedBinding* suggested) {
    const XrResult result = next.suggest_bindings(instance, suggested);
    XrPath gaze{};
    if (XR_SUCCEEDED(result) && next.string_to_path && XR_SUCCEEDED(next.string_to_path(instance, gaze_profile, &gaze))) {
        std::lock_guard lock(mutex);
        auto& actions = suggested->interactionProfile == gaze ? gaze_actions : other_actions;
        for (std::uint32_t i = 0; i < suggested->countSuggestedBindings; ++i) actions.insert(suggested->suggestedBindings[i].action);
    }
    return result;
}

void forget_session_locked() {
    session = XR_NULL_HANDLE;
    head_space = local_space = XR_NULL_HANDLE;
    view_spaces.clear();
    action_spaces.clear();
    filter.clear();
}
XRAPI_ATTR XrResult XRAPI_CALL hook_CreateSession(XrInstance instance, const XrSessionCreateInfo* info, XrSession* out) {
    const XrResult result = next.create_session(instance, info, out);
    if (XR_FAILED(result)) return result;
    {
        std::lock_guard lock(mutex);
        if (session != XR_NULL_HANDLE) {
            log("another session while the first exists: only the first is smoothed");
            return result;
        }
    }
    XrReferenceSpaceCreateInfo space{XR_TYPE_REFERENCE_SPACE_CREATE_INFO};
    space.poseInReferenceSpace.orientation.w = 1.0f;
    space.referenceSpaceType = XR_REFERENCE_SPACE_TYPE_VIEW;
    XrSpace head{}, local{};
    const XrResult head_result = next.create_reference_space(*out, &space, &head);
    space.referenceSpaceType = XR_REFERENCE_SPACE_TYPE_LOCAL;
    const XrResult local_result = next.create_reference_space(*out, &space, &local);
    if (XR_FAILED(head_result) || XR_FAILED(local_result)) {
        if (XR_SUCCEEDED(head_result)) next.destroy_space(head);
        if (XR_SUCCEEDED(local_result)) next.destroy_space(local);
        log("the layer's own spaces could not be made (%d, %d): no smoothing in this session", head_result, local_result);
        return result;
    }
    std::lock_guard lock(mutex);
    forget_session_locked();
    session = *out;
    head_space = head;
    local_space = local;
    window = {GetTickCount64(), 0, 0, 0, filter.starts()};
    log("session: smoothing %s", smoothing_on() ? "on" : "off");
    return result;
}
XRAPI_ATTR XrResult XRAPI_CALL hook_DestroySession(XrSession asked) {
    XrSpace head{}, local{};
    {
        std::lock_guard lock(mutex);
        if (asked == session && session != XR_NULL_HANDLE) {
            head = head_space;
            local = local_space;
            forget_session_locked();
        }
    }
    if (head != XR_NULL_HANDLE) next.destroy_space(head);
    if (local != XR_NULL_HANDLE) next.destroy_space(local);
    return next.destroy_session(asked);
}
XRAPI_ATTR XrResult XRAPI_CALL hook_DestroyInstance(XrInstance instance) {
    bool last{};
    {
        std::lock_guard lock(mutex);
        last = --live_instances <= 0;
        if (last) {
            forget_session_locked();
            gaze_actions.clear();
            other_actions.clear();
        }
    }
    if (last) stop_worker();
    return next.destroy_instance(instance);
}

// Before this layer's instance exists the loader has not said what is below it, and OFXR asks then: it adds
// XR_KHR_D3D12_enable, which frame generation in DCS runs on, only when it is told the runtime has it. Without this layer
// the runtime itself answers. It is loaded already (the loader loads it before any layer), and its one export gives its
// functions, as the loader gets them.
struct Loaded { PFN_xrGetInstanceProcAddr runtime{}; bool bridge{}; };
Loaded loaded_modules() {
    Loaded found;
    std::array<HMODULE, 1024> modules{};
    DWORD bytes{};
    if (!K32EnumProcessModules(GetCurrentProcess(), modules.data(), static_cast<DWORD>(sizeof modules), &bytes)) return found;
    const std::size_t count = (std::min)(modules.size(), static_cast<std::size_t>(bytes / sizeof(HMODULE)));
    for (std::size_t i = 0; i < count; ++i) {
        wchar_t path[MAX_PATH]{};
        GetModuleFileNameW(modules[i], path, MAX_PATH);
        std::wstring name = path;
        name.erase(0, name.find_last_of(L"\\/") + 1);
        for (wchar_t& c : name) c = c >= L'A' && c <= L'Z' ? static_cast<wchar_t>(c + 32) : c;
        // The names DeploymentPlanner knows the bridge by.
        if (name.find(L"eye_trackers") != std::wstring::npos || name.find(L"eyetrackers") != std::wstring::npos) found.bridge = true;
        const auto negotiate = reinterpret_cast<PFN_xrNegotiateLoaderRuntimeInterface>(
            reinterpret_cast<void*>(GetProcAddress(modules[i], "xrNegotiateLoaderRuntimeInterface")));
        if (!negotiate || found.runtime) continue;
        XrNegotiateLoaderInfo loader{XR_LOADER_INTERFACE_STRUCT_LOADER_INFO, XR_LOADER_INFO_STRUCT_VERSION, sizeof(XrNegotiateLoaderInfo),
            1, XR_CURRENT_LOADER_RUNTIME_VERSION, XR_MAKE_VERSION(1, 0, 0), XR_MAKE_VERSION(1, 0x3ff, 0xfff)};
        XrNegotiateRuntimeRequest request{};
        request.structType = XR_LOADER_INTERFACE_STRUCT_RUNTIME_REQUEST;
        request.structVersion = XR_RUNTIME_INFO_STRUCT_VERSION;
        request.structSize = sizeof request;
        if (negotiate(&loader, &request) == XR_SUCCESS) found.runtime = request.getInstanceProcAddr;
    }
    return found;
}

// The runtime's list, and the eye gaze when the bridge below gives it: a layer above that does not find it in the list
// takes the headset for one without eye tracking.
std::atomic<PFN_xrEnumerateInstanceExtensionProperties> runtime_extensions{};
XRAPI_ATTR XrResult XRAPI_CALL extensions_with_gaze(const char* layer, std::uint32_t capacity, std::uint32_t* count, XrExtensionProperties* properties) {
    const auto below = runtime_extensions.load();
    if (layer || !count) return below(layer, capacity, count, properties);
    std::uint32_t size{};
    XrResult result = below(nullptr, 0, &size, nullptr);
    if (XR_FAILED(result)) return result;
    std::vector<XrExtensionProperties> all(size, XrExtensionProperties{XR_TYPE_EXTENSION_PROPERTIES});
    if (size && XR_FAILED(result = below(nullptr, size, &size, all.data()))) return result;
    all.resize(size);
    const auto is_gaze = [](const XrExtensionProperties& e) { return std::strcmp(e.extensionName, XR_EXT_EYE_GAZE_INTERACTION_EXTENSION_NAME) == 0; };
    if (std::none_of(all.begin(), all.end(), is_gaze)) {
        XrExtensionProperties gaze{XR_TYPE_EXTENSION_PROPERTIES};
        std::memcpy(gaze.extensionName, XR_EXT_EYE_GAZE_INTERACTION_EXTENSION_NAME, sizeof XR_EXT_EYE_GAZE_INTERACTION_EXTENSION_NAME);
        gaze.extensionVersion = XR_EXT_eye_gaze_interaction_SPEC_VERSION;
        all.push_back(gaze);
    }
    *count = static_cast<std::uint32_t>(all.size());
    if (capacity == 0) return XR_SUCCESS;
    if (capacity < all.size()) return XR_ERROR_SIZE_INSUFFICIENT;
    for (std::size_t i = 0; i < all.size(); ++i) {
        std::memcpy(properties[i].extensionName, all[i].extensionName, sizeof all[i].extensionName);
        properties[i].extensionVersion = all[i].extensionVersion;
    }
    return XR_SUCCESS;
}

XRAPI_ATTR XrResult XRAPI_CALL hook_GetInstanceProcAddr(XrInstance instance, const char* name, PFN_xrVoidFunction* function) {
    // Without an instance, never what an earlier one had below it: that may be gone.
    if (instance == XR_NULL_HANDLE || next.get == nullptr) {
        if (!function) return XR_ERROR_VALIDATION_FAILURE;
        *function = nullptr;
        if (instance != XR_NULL_HANDLE || !name || std::strcmp(name, "xrEnumerateInstanceExtensionProperties") != 0) return XR_ERROR_FUNCTION_UNSUPPORTED;
        const Loaded loaded = loaded_modules();
        log("asked for the runtime's extensions without an instance: %s%s", loaded.runtime ? "the runtime answers" : "no runtime found, no answer",
            loaded.runtime && loaded.bridge ? ", with the eye gaze of the eye-tracker bridge" : "");
        if (!loaded.runtime) return XR_ERROR_FUNCTION_UNSUPPORTED;
        const XrResult result = loaded.runtime(instance, name, function);
        if (XR_SUCCEEDED(result) && *function && loaded.bridge) {
            runtime_extensions.store(reinterpret_cast<PFN_xrEnumerateInstanceExtensionProperties>(*function));
            *function = reinterpret_cast<PFN_xrVoidFunction>(extensions_with_gaze);
        }
        return result;
    }
    const XrResult result = next.get(instance, name, function);
    if (XR_FAILED(result) || !name || !function || !*function) return result;
    const auto answer = [&](const char* own, const void* below, auto hook) {
        if (below && std::strcmp(name, own) == 0) *function = reinterpret_cast<PFN_xrVoidFunction>(hook);
    };
#define DCSVR_ANSWER(fn, member, hook) answer(fn, reinterpret_cast<const void*>(next.member), hook)
    DCSVR_ANSWER("xrDestroyInstance", destroy_instance, hook_DestroyInstance);
    DCSVR_ANSWER("xrCreateSession", create_session, hook_CreateSession);
    DCSVR_ANSWER("xrDestroySession", destroy_session, hook_DestroySession);
    DCSVR_ANSWER("xrCreateReferenceSpace", create_reference_space, hook_CreateReferenceSpace);
    DCSVR_ANSWER("xrCreateAction", create_action, hook_CreateAction);
    DCSVR_ANSWER("xrLocateHandJointsEXT", locate_hand_joints, hook_LocateHandJointsEXT);
    DCSVR_ANSWER("xrCreateActionSpace", create_action_space, hook_CreateActionSpace);
    DCSVR_ANSWER("xrDestroySpace", destroy_space, hook_DestroySpace);
    DCSVR_ANSWER("xrSuggestInteractionProfileBindings", suggest_bindings, hook_SuggestInteractionProfileBindings);
    DCSVR_ANSWER("xrPollEvent", poll_event, hook_PollEvent);
    DCSVR_ANSWER("xrLocateViews", locate_views, hook_LocateViews);
    DCSVR_ANSWER("xrLocateSpace", locate_space, hook_LocateSpace);
    DCSVR_ANSWER("xrLocateSpaces", locate_spaces, hook_LocateSpaces);
    DCSVR_ANSWER("xrLocateSpacesKHR", locate_spaces_khr, hook_LocateSpacesKHR);
#undef DCSVR_ANSWER
    return result;
}

void read_key_locked() {
    wchar_t text[64]{};
    const DWORD size = GetEnvironmentVariableW(L"DCSVR_SMOOTH_HOTKEY", text, 64);
    std::string narrow;
    for (DWORD i = 0; i < size && i < 64 && text[i]; ++i) narrow += text[i] < 128 ? static_cast<char>(text[i]) : '?';
    key = {};
    if (!narrow.empty() && !parse_key(narrow, key)) log("key: DCSVR_SMOOTH_HOTKEY=%s is no key: none", narrow.c_str());
    else log("key: %d:%d%s", key.vk, key.modifiers, key.vk ? "" : " (none)");
}

XRAPI_ATTR XrResult XRAPI_CALL hook_CreateApiLayerInstance(const XrInstanceCreateInfo* info, const XrApiLayerCreateInfo* layer_info, XrInstance* instance) {
    if (!info || !layer_info || !layer_info->nextInfo || !layer_info->nextInfo->nextGetInstanceProcAddr || !layer_info->nextInfo->nextCreateApiLayerInstance)
        return XR_ERROR_INITIALIZATION_FAILED;
    XrApiLayerCreateInfo below = *layer_info;
    below.nextInfo = layer_info->nextInfo->next;
    const XrResult result = layer_info->nextInfo->nextCreateApiLayerInstance(info, &below, instance);
    if (XR_FAILED(result)) return result;
    Next found;
    found.get = layer_info->nextInfo->nextGetInstanceProcAddr;
    const auto load = [&](const char* name, auto& function) {
        PFN_xrVoidFunction f{};
        if (XR_SUCCEEDED(found.get(*instance, name, &f)) && f) function = reinterpret_cast<std::decay_t<decltype(function)>>(f);
    };
    load("xrDestroyInstance", found.destroy_instance);
    load("xrCreateSession", found.create_session);
    load("xrDestroySession", found.destroy_session);
    load("xrCreateReferenceSpace", found.create_reference_space);
    load("xrCreateAction", found.create_action);
    load("xrLocateHandJointsEXT", found.locate_hand_joints);
    load("xrCreateActionSpace", found.create_action_space);
    load("xrDestroySpace", found.destroy_space);
    load("xrSuggestInteractionProfileBindings", found.suggest_bindings);
    load("xrStringToPath", found.string_to_path);
    load("xrPollEvent", found.poll_event);
    load("xrLocateViews", found.locate_views);
    load("xrLocateSpace", found.locate_space);
    load("xrLocateSpaces", found.locate_spaces);
    load("xrLocateSpacesKHR", found.locate_spaces_khr);
    // Without the functions every answer needs there is no smoothing: the session hook is left out, so none ever starts.
    if (!found.create_reference_space || !found.destroy_space || !found.locate_views || !found.locate_space) found.create_session = nullptr;
    next = found;
    XrPath eyes{};
    if (found.string_to_path && XR_FAILED(found.string_to_path(*instance, "/user/eyes_ext", &eyes))) eyes = XR_NULL_PATH;
    std::string text;
    FILETIME time{};
    const bool file = read_ini(text, time);
    read_time = file ? time : FILETIME{};  // before the worker, which has it from then on
    start_worker();
    std::lock_guard lock(mutex);
    ++live_instances;
    log("instance created for %s%s", info->applicationInfo.applicationName, found.create_session ? "" : "; a function is missing below: no smoothing");
    if (!file) log("settings: HeadSmoothing.ini could not be read: off until it can be");
    {
        std::lock_guard pending_lock(pending_mutex);
        pending.reset();
    }
    eyes_path = eyes;
    key_off = key_down = false;
    check_schedule.reset();
    read_key_locked();
    apply_settings_locked(parse_settings(text));
    return result;
}

}  // namespace

extern "C" __declspec(dllexport) XRAPI_ATTR XrResult XRAPI_CALL xrNegotiateLoaderApiLayerInterface(
    const XrNegotiateLoaderInfo* loader_info, const char* requested_layer_name, XrNegotiateApiLayerRequest* request) {
    if (!loader_info || !request || loader_info->structType != XR_LOADER_INTERFACE_STRUCT_LOADER_INFO ||
        request->structType != XR_LOADER_INTERFACE_STRUCT_API_LAYER_REQUEST ||
        loader_info->minInterfaceVersion > XR_CURRENT_LOADER_API_LAYER_VERSION || loader_info->maxInterfaceVersion < XR_CURRENT_LOADER_API_LAYER_VERSION ||
        !requested_layer_name || std::strcmp(requested_layer_name, layer_name) != 0)
        return XR_ERROR_INITIALIZATION_FAILED;
    request->layerInterfaceVersion = XR_CURRENT_LOADER_API_LAYER_VERSION;
    request->layerApiVersion = (std::min)(loader_info->maxApiVersion, XR_CURRENT_API_VERSION);
    request->getInstanceProcAddr = hook_GetInstanceProcAddr;
    request->createApiLayerInstance = hook_CreateApiLayerInstance;
    return XR_SUCCESS;
}

BOOL WINAPI DllMain(HINSTANCE module, DWORD reason, LPVOID reserved) {
    if (reason == DLL_PROCESS_ATTACH) {
        DisableThreadLibraryCalls(module);
        wchar_t path[MAX_PATH]{};
        GetModuleFileNameW(module, path, MAX_PATH);
        module_dir = path;
        module_dir = module_dir.substr(0, module_dir.find_last_of(L"\\/") + 1);
        open_log();
        log("%s loaded", layer_name);
    } else if (reason == DLL_PROCESS_DETACH && !reserved) {
        log_queue.write(log_file);
        if (log_file) std::fclose(log_file);
    } else if (reason == DLL_PROCESS_DETACH) {
        log_queue.write_at_exit(log_file);  // the process ends: other threads may have died holding a lock
    }
    return TRUE;
}
