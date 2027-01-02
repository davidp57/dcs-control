// Head view: an OpenXR API layer that turns and moves the view further than the head: Pivot (the head's turn multiplied)
// and snap views (a key shows another view). It sits under Quad Views and above frame generation. docs/HEAD_VIEW.md.
//
// For each display time the head is turned once (head_view_state.hpp, kept in history.hpp) and every answer about that time
// is made from it: the views, the VIEW space in any base and anything in a VIEW base. What is fixed to the head stays as the
// runtime gives it: the eyes in the head, and the gaze relative to the head.
//
// In xrEndFrame every pose that DCS drew with gets its real head back. Frame generation and the runtime then work with the
// head the headset has; with the turned one they would correct every image by the added angle.
#include <windows.h>
#include <psapi.h>
#include <share.h>

#include <algorithm>
#include <array>
#include <atomic>
#include <cmath>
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

#include "../pupil_shift/settings_io.hpp"
#include "history.hpp"
#include "key_reader.hpp"
#include "settings.hpp"

namespace {

using namespace head_view;
namespace io = pupil_shift::io;  // the log queue, the worker thread and the file check's rhythm: the same as pupil shift's

constexpr const char* layer_name = "XR_APILAYER_DCSVR_head_view";
constexpr const char* gaze_profile = "/interaction_profiles/ext/eye_gaze_interaction";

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
    PFN_xrEndFrame end_frame{};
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
// HeadView.log, or HeadView.<pid>.log while an earlier DCS that has not ended yet holds it. Those of earlier
// sessions go: deleting one a running DCS holds fails, and it stays.
void open_log() {
    const std::wstring own = module_dir + L"HeadView.log";
    log_file = _wfsopen(own.c_str(), L"w", _SH_DENYWR);
    WIN32_FIND_DATAW found;
    const HANDLE search = FindFirstFileW((module_dir + L"HeadView.*.log").c_str(), &found);
    if (search != INVALID_HANDLE_VALUE) {
        do {
            const std::wstring name = found.cFileName;  // "HeadView.<digits>.log" only
            constexpr std::size_t before = 9, after = 4;
            if (name.size() > before + after && name.substr(before, name.size() - before - after).find_first_not_of(L"0123456789") == std::wstring::npos)
                DeleteFileW((module_dir + name).c_str());
        } while (FindNextFileW(search, &found));
        FindClose(search);
    }
    if (!log_file) log_file = _wfsopen((module_dir + L"HeadView." + std::to_wstring(GetCurrentProcessId()) + L".log").c_str(), L"w", _SH_DENYWR);
}

// ---- State, under the mutex. No call to the layer below is made while it is held --------------------------------------
std::mutex mutex;
int live_instances{};
// Made while another one has its session: those calls go straight down, and nothing of the flight changes.
std::unordered_map<XrInstance, PFN_xrGetInstanceProcAddr> bystanders;
XrSession session{};
XrSpace head_space{}, local_space{};                 // the layer's own VIEW and LOCAL, unknown to the layers above
std::unordered_set<XrSpace> view_spaces;             // theirs
struct ActionSpace { XrAction action{}; bool any{}, eyes{}; };  // made for no one input in particular, or for the eyes'
std::unordered_map<XrSpace, ActionSpace> action_spaces;
std::unordered_set<XrAction> gaze_actions, other_actions;  // suggested for the OpenXR eye gaze; for a controller
XrPath eyes_path{};
Settings settings;
Wanted wanted;
std::array<bool, kSnapViews> held{};
History history;
Recentre recentre;
bool runtime_tells{};  // this runtime says when it recentres
ULONGLONG awake_at{};  // when the view was last not the head's own
struct Window {        // one line in the log now and then
    ULONGLONG since{};
    unsigned images{}, by_time{}, unknown{};
} window;

// ---- The keys: the app writes them into a block of shared memory (dcsvr_head_keys.h) ----------------------------------
HANDLE key_mapping{};
const volatile dcsvr_head_keys::Block* key_block{};
KeyReader key_reader;
void open_key_block() {
    if (key_block) return;
    const std::wstring name = dcsvr_head_keys::block_name_start + std::to_wstring(GetCurrentProcessId());
    if (!key_mapping) key_mapping = CreateFileMappingW(INVALID_HANDLE_VALUE, nullptr, PAGE_READWRITE, 0, sizeof(dcsvr_head_keys::Block), name.c_str());
    if (key_mapping) key_block = static_cast<const volatile dcsvr_head_keys::Block*>(MapViewOfFile(key_mapping, FILE_MAP_READ, 0, 0, sizeof(dcsvr_head_keys::Block)));
    if (!key_block) log("keys: the block could not be opened (%lu): no key reaches the view", GetLastError());
}
void close_key_block() {
    if (key_block) UnmapViewOfFile(const_cast<const dcsvr_head_keys::Block*>(key_block));
    if (key_mapping) CloseHandle(key_mapping);
    key_block = nullptr;
    key_mapping = nullptr;
}
void log_wanted(const char* why, const Wanted& before) {
    if (wanted.pivot != before.pivot) log("%s: pivot %s", why, wanted.pivot ? "on" : "off");
    if (wanted.origin_asked != before.origin_asked) log("%s: origin %s", why, wanted.origin ? "set" : "released");
    if (wanted.snap >= 0 && wanted.snap_asked != before.snap_asked)
        log("%s: snap view %d %s", why, wanted.snap + 1, settings.names[static_cast<std::size_t>(wanted.snap)].c_str());
    else if (wanted.snap < 0 && before.snap >= 0) log("%s: snap view %d ends", why, before.snap + 1);
}

// ---- HeadView.ini: read on the worker when a frame asks and its write time changed, taken by a later frame -------
std::mutex pending_mutex;
std::optional<Settings> pending;
FILETIME read_time{};  // the worker's (and the instance creation's, before there is one)
std::atomic<unsigned> checks_wanted{}, checks_done{};
io::CheckSchedule check_schedule;

// The file's text and its write time through one handle, so they belong together. False: missing, or held by its writer.
bool read_ini(std::string& text, FILETIME& time) {
    const HANDLE file = CreateFileW((module_dir + L"HeadView.ini").c_str(), GENERIC_READ,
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
    if (!GetFileAttributesExW((module_dir + L"HeadView.ini").c_str(), GetFileExInfoStandard, &data) ||
        CompareFileTime(&data.ftLastWriteTime, &read_time) == 0) return;
    std::string text;
    FILETIME time{};
    if (!read_ini(text, time)) return;  // asked again at the next check
    read_time = time;
    std::lock_guard lock(pending_mutex);
    pending = parse_settings(text);
}
void log_settings() {
    const PivotSettings& p = settings.views.pivot;
    log("settings: [Pivot] Enabled=%d ActiveAtStart=%d Yaw x%.3g after %.3g, at most %.3g; Pitch x%.3g after %.3g, at most %.3g; RampSeconds=%.3g Smoothing=%.3g ApplyToSnapViews=%d",
        p.enabled ? 1 : 0, p.active_at_start ? 1 : 0, p.yaw.multiplier, p.yaw.deadzone, p.yaw.max_extra, p.pitch.multiplier, p.pitch.deadzone, p.pitch.max_extra,
        p.ramp_seconds, p.smoothing, p.apply_to_snap_views ? 1 : 0);
    for (std::size_t i = 0; i < settings.names.size(); ++i) {
        const SnapView& v = settings.views.snaps[i];
        if (v.defined) log("settings: snap view %d \"%s\": %.4g right, %.4g up; %.3g cm right, %.3g up, %.3g ahead; %.3g s%s", static_cast<int>(i) + 1, settings.names[i].c_str(),
            -v.offset.yaw / kDegree, v.offset.pitch / kDegree, v.offset.right * 100, v.offset.up * 100, v.offset.forward * 100, v.seconds, v.hold ? ", while held" : "");
    }
    for (const std::string& problem : settings.problems) log("settings: %s", problem.c_str());
}
void apply_settings_locked(Settings&& s) {
    const Wanted before = wanted;
    const bool was = settings.views.pivot.enabled;
    settings = std::move(s);
    const PivotSettings& p = settings.views.pivot;
    if (!p.enabled || !was) {
        wanted.pivot = p.enabled && p.active_at_start;
        wanted.pivot_held = false;  // a key still down counts at the next look
    }
    if (wanted.snap >= 0 && !settings.views.snaps[static_cast<std::size_t>(wanted.snap)].defined) wanted.snap = -1;
    log_settings();
    log_wanted("settings", before);
}

void worker_round() {
    const unsigned asked = checks_wanted.load(std::memory_order_acquire);
    if (asked != checks_done.load(std::memory_order_relaxed)) {
        check_ini();
        checks_done.store(asked, std::memory_order_release);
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
    log("the worker thread could not start: HeadView.ini is not read again in flight");
}
// Never waits: the last xrDestroyInstance can run under the loader lock (io::Worker).
void stop_worker() {
    if (!worker.running()) return;
    log_async.store(false, std::memory_order_release);
    worker.stop();
    log_queue.try_write(log_file, std::chrono::milliseconds(100));
}

// Each xrLocateViews: the settings the worker read, the next check, the keys.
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
    if (!key_block) return;
    const Wanted before = wanted;
    apply_keys(wanted, key_reader.read(*key_block, GetTickCount64()), held, settings.views);
    log_wanted("key", before);
}

// ---- Poses ------------------------------------------------------------------------------------------------------------
static_assert(sizeof(RawPose) == sizeof(XrPosef));
RawPose raw(const XrPosef& p) { RawPose r; std::memcpy(r.v.data(), &p, sizeof p); return r; }
Pose from_xr(const XrPosef& p) { return pose_of(raw(p)); }
XrPosef xr_of(const RawPose& r) { XrPosef p; std::memcpy(&p, r.v.data(), sizeof p); return p; }
XrPosef to_xr(const Pose& p) { return xr_of(raw_of(p)); }
bool usable(const Pose& p) {
    const double n = p.q.x * p.q.x + p.q.y * p.q.y + p.q.z * p.q.z + p.q.w * p.q.w;
    return n > 0.5 && n < 2 && std::isfinite(p.p.x + p.p.y + p.p.z);
}

// The runtime's own answer. `placed`: its position counts too, not only its rotation; without it asked for, it has to.
bool real_pose(XrSpace space, XrSpace base, XrTime time, Pose& out, bool* placed = nullptr) {
    XrSpaceLocation location{XR_TYPE_SPACE_LOCATION};
    if (XR_FAILED(next.locate_space(space, base, time, &location)) || !(location.locationFlags & XR_SPACE_LOCATION_ORIENTATION_VALID_BIT)) return false;
    const bool has_place = (location.locationFlags & XR_SPACE_LOCATION_POSITION_VALID_BIT) != 0;
    if (placed) *placed = has_place;
    else if (!has_place) return false;
    out = from_xr(location.pose);
    if (!has_place && !std::isfinite(out.p.x + out.p.y + out.p.z)) out.p = {};
    if (!usable(out)) return false;
    out.q = normalized(out.q);
    return true;
}

// The turn of a display time.
struct Turn { bool turned{}; Pose way; };  // Record's

// False: this layer has nothing to do with this time, and nothing is remembered of it.
bool turn_at(XrTime time, Turn& out) {
    XrSession asked{};
    XrSpace head{}, local{};
    const auto known = [&] {
        const Record* r = history.find(time);
        if (r) out = {r->turned, r->way};
        return r != nullptr;
    };
    const auto remember = [&](Record& r) {
        r.time = time;
        history.add(r);
        out = {r.turned, r.way};
    };
    {
        std::lock_guard lock(mutex);
        if (session == XR_NULL_HANDLE) return false;
        const ULONGLONG now = GetTickCount64();
        if (!settings.views.any()) {
            const Record* newest = history.newest();
            if (!newest) return false;
            if (!newest->state.idle()) awake_at = now;
            else if (now - awake_at > 1000) {  // no image drawn from a turned head is on its way any more
                history.clear();
                // The origin went with it: an old request must not set one where the head is when something comes on again.
                wanted.origin = false;
                wanted.origin_asked = 0;
                return false;
            }
        }
        if (known()) return true;
        double seconds{};
        Record r;
        r.state = history.before(time, seconds);
        if (r.state.asleep(wanted)) {
            remember(r);
            return true;
        }
        asked = session;
        head = head_space;
        local = local_space;
    }
    Pose real;
    bool placed{};
    const bool located = real_pose(head, local, time, real, &placed);
    std::lock_guard lock(mutex);
    if (session != asked) return false;
    if (known()) return true;  // another thread asked for the same time meanwhile: both get the first one's answer
    double seconds{};
    Record r;
    r.state = history.before(time, seconds);
    if (located) {
        advance(r.state, settings.views, wanted, recentre, runtime_tells, time, real, placed, seconds);
        if (r.state.silent_recentre) log("the head moved faster than a head can and the runtime said nothing: taken as a recentre");
        r.turned = r.state.adds();
        if (r.turned) r.way = turned_head(r.state, real) * inverse(real);
    } else {
        r.state.last_place.reset();  // where it comes back says nothing about its speed
    }
    remember(r);
    return true;
}

// The layers' VIEW spaces and the eye gaze move with the head, everything else does not.
bool tied_locked(XrSpace space) {
    if (view_spaces.count(space)) return true;
    // One action can serve the eyes and a controller: such a space is the eyes' only when it was made for them.
    const auto a = action_spaces.find(space);
    return a != action_spaces.end() && gaze_actions.count(a->second.action) &&
        (a->second.eyes || (a->second.any && !other_actions.count(a->second.action)));
}

// One answer of xrLocateSpace(s), turned when exactly one side moves with the head.
void turn_location(XrSpace space, XrSpace base, XrTime time, XrSpaceLocationFlags flags, XrPosef& pose) {
    bool tied{}, base_tied{};
    XrSpace own_local{};
    {
        std::lock_guard lock(mutex);
        if (session == XR_NULL_HANDLE) return;
        tied = tied_locked(space);
        base_tied = tied_locked(base);
        own_local = local_space;
    }
    Turn turn;
    Pose local;
    if (tied == base_tied || !turn_at(time, turn) || !turn.turned || !(flags & XR_SPACE_LOCATION_ORIENTATION_VALID_BIT) ||
        !real_pose(own_local, tied ? base : space, time, local)) return;
    const Pose way = in_space(turn.way, local);
    pose = to_xr(tied ? way * from_xr(pose) : inverse(way * inverse(from_xr(pose))));
}

// ---- The functions the layer answers ----------------------------------------------------------------------------------
XRAPI_ATTR XrResult XRAPI_CALL hook_LocateViews(XrSession asked, const XrViewLocateInfo* info, XrViewState* state, std::uint32_t capacity,
    std::uint32_t* count, XrView* views) {
    XrSpace own_local{};
    bool tied{}, ours{};
    {
        std::lock_guard lock(mutex);
        poll_locked();
        ours = session != XR_NULL_HANDLE && asked == session;
        own_local = local_space;
        tied = info && tied_locked(info->space);
    }
    const XrResult result = next.locate_views(asked, info, state, capacity, count, views);
    // Relative to the head the eyes are where they are, turned or not.
    if (XR_FAILED(result) || !ours || tied || capacity == 0 || !views) return result;
    Turn turn;
    if (!turn_at(info->displayTime, turn) || !(state->viewStateFlags & XR_VIEW_STATE_ORIENTATION_VALID_BIT)) return result;
    Given given;
    given.space = static_cast<std::uint64_t>(reinterpret_cast<std::uintptr_t>(info->space));
    given.count = (std::min)(static_cast<std::size_t>(*count), kMostViews);
    Pose way;
    if (turn.turned) {
        if (!real_pose(own_local, info->space, info->displayTime, given.local_in_space)) return result;
        way = in_space(turn.way, given.local_in_space);
    }
    for (std::uint32_t i = 0; i < *count; ++i) {
        const RawPose real = raw(views[i].pose);
        if (turn.turned) views[i].pose = to_xr(way * pose_of(real));
        if (i < given.count) {
            given.real[i] = real;
            given.turned[i] = raw(views[i].pose);
        }
    }
    std::lock_guard lock(mutex);
    history.gave(info->displayTime, given);
    return result;
}

// A composition layer that DCS placed in the world of the turned head, on its way down.
struct Image {
    Turn turn;
    XrTime time{};
    std::optional<Given> given;
};
bool image_of_locked(XrTime time, XrSpace space, const std::vector<RawPose>& poses, Image& out) {
    const History::Drawn drawn = history.drawn_from(time, static_cast<std::uint64_t>(reinterpret_cast<std::uintptr_t>(space)), poses.data(), poses.size());
    if (!drawn.record) return false;
    out = {{drawn.record->turned, drawn.record->way}, drawn.record->time, drawn.given ? std::optional(*drawn.given) : std::nullopt};
    return true;
}
// The way back to the real head in `space`. False: it cannot be known.
bool way_back(const Image& image, XrSpace space, XrSpace own_local, Pose& back) {
    Pose local;
    if (image.given) local = image.given->local_in_space;
    else if (!real_pose(own_local, space, image.time, local)) return false;
    back = inverse(in_space(image.turn.way, local));
    return true;
}
void note_image_locked(bool known, bool by_time) {
    if (!known && window.unknown++ == 0) log("an image came back that belongs to no display time this layer knows: it goes down as it is");
    if (by_time) ++window.by_time;
    ++window.images;
    const ULONGLONG now = GetTickCount64();
    if (now - window.since < 60'000) return;
    log("%u images in %.0f s, %u found by their time alone, %u not known", window.images, static_cast<double>(now - window.since) / 1000, window.by_time, window.unknown);
    window = {now, 0, 0, window.unknown};
}

XRAPI_ATTR XrResult XRAPI_CALL hook_EndFrame(XrSession asked, const XrFrameEndInfo* info) {
    XrSpace own_local{};
    {
        std::lock_guard lock(mutex);
        if (!info || asked != session || session == XR_NULL_HANDLE || history.empty() || !info->layers) own_local = XR_NULL_HANDLE;
        else own_local = local_space;
    }
    if (own_local == XR_NULL_HANDLE) return next.end_frame(asked, info);

    std::vector<const XrCompositionLayerBaseHeader*> layers(info->layers, info->layers + info->layerCount);
    std::vector<XrCompositionLayerProjection> projections(info->layerCount);
    std::vector<std::vector<XrCompositionLayerProjectionView>> views(info->layerCount);
    std::vector<XrCompositionLayerQuad> quads(info->layerCount);
    std::optional<Image> frame;  // what the picture itself was drawn from: the quads over it were placed with the same head
    bool changed{};
    std::vector<RawPose> poses;
    for (std::uint32_t i = 0; i < info->layerCount; ++i) {
        if (!layers[i] || layers[i]->type != XR_TYPE_COMPOSITION_LAYER_PROJECTION) continue;
        const auto& projection = *reinterpret_cast<const XrCompositionLayerProjection*>(layers[i]);
        if (!projection.views || projection.viewCount == 0) continue;
        poses.clear();
        for (std::uint32_t v = 0; v < projection.viewCount; ++v) poses.push_back(raw(projection.views[v].pose));
        Image image;
        {
            std::lock_guard lock(mutex);
            if (tied_locked(projection.space)) continue;  // relative to the head nothing was turned
            const bool known = image_of_locked(info->displayTime, projection.space, poses, image);
            note_image_locked(known, known && !image.given);
            if (!known) continue;
        }
        if (!frame) frame = image;
        Pose back;
        if (!image.turn.turned || !way_back(image, projection.space, own_local, back)) continue;
        views[i].assign(projection.views, projection.views + projection.viewCount);
        for (std::size_t v = 0; v < poses.size(); ++v) {
            // A pose that comes back as it was given is the runtime's own again, to the bit.
            const bool same = image.given && v < image.given->count && image.given->turned[v] == poses[v];
            views[i][v].pose = same ? xr_of(image.given->real[v]) : to_xr(back * pose_of(poses[v]));
        }
        projections[i] = projection;
        projections[i].views = views[i].data();
        layers[i] = reinterpret_cast<const XrCompositionLayerBaseHeader*>(&projections[i]);
        changed = true;
    }
    for (std::uint32_t i = 0; i < info->layerCount; ++i) {
        if (!layers[i] || layers[i]->type != XR_TYPE_COMPOSITION_LAYER_QUAD) {
            static std::atomic<bool> said{};
            if (frame && frame->turn.turned && layers[i] && layers[i]->type != XR_TYPE_COMPOSITION_LAYER_PROJECTION && !said.exchange(true))
                log("a composition layer of type %d is not put back to the real head: DCS uses none", static_cast<int>(layers[i]->type));
            continue;
        }
        const auto& quad = *reinterpret_cast<const XrCompositionLayerQuad*>(layers[i]);
        Image image;
        {
            std::lock_guard lock(mutex);
            if (tied_locked(quad.space)) continue;
            if (frame) image = {frame->turn, frame->time, std::nullopt};
            else if (!image_of_locked(info->displayTime, quad.space, {}, image)) continue;
        }
        Pose back;
        if (!image.turn.turned || !way_back(image, quad.space, own_local, back)) continue;
        quads[i] = quad;
        quads[i].pose = to_xr(back * from_xr(quad.pose));
        layers[i] = reinterpret_cast<const XrCompositionLayerBaseHeader*>(&quads[i]);
        changed = true;
    }
    if (!changed) return next.end_frame(asked, info);
    XrFrameEndInfo below = *info;
    below.layers = layers.data();
    return next.end_frame(asked, &below);
}

XRAPI_ATTR XrResult XRAPI_CALL hook_LocateSpace(XrSpace space, XrSpace base, XrTime time, XrSpaceLocation* location) {
    const XrResult result = next.locate_space(space, base, time, location);
    if (XR_SUCCEEDED(result)) turn_location(space, base, time, location->locationFlags, location->pose);
    return result;
}

XrResult locate_spaces(PFN_xrLocateSpaces below, XrSession asked, const XrSpacesLocateInfo* info, XrSpaceLocations* out) {
    const XrResult result = below(asked, info, out);
    if (XR_SUCCEEDED(result))
        for (std::uint32_t i = 0; i < (std::min)(info->spaceCount, out->locationCount); ++i)
            turn_location(info->spaces[i], info->baseSpace, info->time, out->locations[i].locationFlags, out->locations[i].pose);
    return result;
}
XRAPI_ATTR XrResult XRAPI_CALL hook_LocateSpaces(XrSession asked, const XrSpacesLocateInfo* info, XrSpaceLocations* out) {
    return locate_spaces(next.locate_spaces, asked, info, out);
}
XRAPI_ATTR XrResult XRAPI_CALL hook_LocateSpacesKHR(XrSession asked, const XrSpacesLocateInfo* info, XrSpaceLocations* out) {
    return locate_spaces(next.locate_spaces_khr, asked, info, out);
}

// Hands the runtime itself tracks, asked for relative to the head: they stay where they are in the room.
XRAPI_ATTR XrResult XRAPI_CALL hook_LocateHandJointsEXT(XrHandTrackerEXT tracker, const XrHandJointsLocateInfoEXT* info, XrHandJointLocationsEXT* out) {
    const XrResult result = next.locate_hand_joints(tracker, info, out);
    if (XR_FAILED(result) || !out->isActive) return result;
    XrSpace own_local{};
    {
        std::lock_guard lock(mutex);
        if (session == XR_NULL_HANDLE || !tied_locked(info->baseSpace)) return result;
        own_local = local_space;
    }
    Turn turn;
    Pose base;
    if (!turn_at(info->time, turn) || !turn.turned || !real_pose(info->baseSpace, own_local, info->time, base)) return result;
    const Pose moved = inverse(turn.way * base) * base;
    for (std::uint32_t i = 0; i < out->jointCount; ++i)
        if (out->jointLocations[i].locationFlags & XR_SPACE_LOCATION_ORIENTATION_VALID_BIT) out->jointLocations[i].pose = to_xr(moved * from_xr(out->jointLocations[i].pose));
    return result;
}

XRAPI_ATTR XrResult XRAPI_CALL hook_PollEvent(XrInstance instance, XrEventDataBuffer* event) {
    const XrResult result = next.poll_event(instance, event);
    if (result == XR_SUCCESS && event->type == XR_TYPE_EVENT_DATA_REFERENCE_SPACE_CHANGE_PENDING) {
        XrEventDataReferenceSpaceChangePending change;
        std::memcpy(&change, event, sizeof change);
        std::lock_guard lock(mutex);
        // LOCAL is the space this layer thinks in; another one that moves changes nothing for it.
        if (session != XR_NULL_HANDLE && change.session == session && change.referenceSpaceType == XR_REFERENCE_SPACE_TYPE_LOCAL) {
            runtime_tells = true;
            recentre = {recentre.count + 1, change.changeTime};
            history.recentred(change.changeTime);
            log("recentred");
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
        if (asked == session && info->referenceSpaceType == XR_REFERENCE_SPACE_TYPE_VIEW) view_spaces.insert(*space);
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
    history.clear();
    wanted = {};
    recentre = {};
    held = {};
}
XRAPI_ATTR XrResult XRAPI_CALL hook_CreateSession(XrInstance instance, const XrSessionCreateInfo* info, XrSession* out) {
    const XrResult result = next.create_session(instance, info, out);
    if (XR_FAILED(result)) return result;
    {
        std::lock_guard lock(mutex);
        if (session != XR_NULL_HANDLE) {
            log("another session while the first exists: only the first is turned");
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
        log("the layer's own spaces could not be made (%d, %d): the view is not turned in this session", head_result, local_result);
        return result;
    }
    std::lock_guard lock(mutex);
    forget_session_locked();
    session = *out;
    head_space = head;
    local_space = local;
    window = {GetTickCount64(), 0, 0, 0};
    wanted.pivot = settings.views.pivot.enabled && settings.views.pivot.active_at_start;
    log("session: %s", !settings.views.any() ? "nothing is on" : wanted.pivot ? "pivot on" : "waiting for a key");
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

// Before this layer's instance exists the loader has not said what is below it, and with Quad Views off the layer right above
// asks then: Cheeky wants to know whether the runtime has the eye gaze. The runtime itself answers. It is loaded already (the loader loads it before any layer), and its one export gives its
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
    PFN_xrGetInstanceProcAddr straight{};
    {
        std::lock_guard lock(mutex);
        if (const auto b = bystanders.find(instance); b != bystanders.end()) straight = b->second;
    }
    if (straight) return straight(instance, name, function);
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
    DCSVR_ANSWER("xrEndFrame", end_frame, hook_EndFrame);
    DCSVR_ANSWER("xrLocateSpace", locate_space, hook_LocateSpace);
    DCSVR_ANSWER("xrLocateSpaces", locate_spaces, hook_LocateSpaces);
    DCSVR_ANSWER("xrLocateSpacesKHR", locate_spaces_khr, hook_LocateSpacesKHR);
#undef DCSVR_ANSWER
    return result;
}

XRAPI_ATTR XrResult XRAPI_CALL hook_CreateApiLayerInstance(const XrInstanceCreateInfo* info, const XrApiLayerCreateInfo* layer_info, XrInstance* instance) {
    if (!info || !layer_info || !layer_info->nextInfo || !layer_info->nextInfo->nextGetInstanceProcAddr || !layer_info->nextInfo->nextCreateApiLayerInstance)
        return XR_ERROR_INITIALIZATION_FAILED;
    XrApiLayerCreateInfo below = *layer_info;
    below.nextInfo = layer_info->nextInfo->next;
    const XrResult result = layer_info->nextInfo->nextCreateApiLayerInstance(info, &below, instance);
    if (XR_FAILED(result)) return result;
    {
        std::lock_guard lock(mutex);
        bystanders.erase(*instance);  // a handle the runtime uses again
        if (session != XR_NULL_HANDLE) {
            bystanders[*instance] = layer_info->nextInfo->nextGetInstanceProcAddr;
            log("another instance while a session runs: this layer does nothing for it");
            return result;
        }
    }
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
    load("xrEndFrame", found.end_frame);
    load("xrLocateViews", found.locate_views);
    load("xrLocateSpace", found.locate_space);
    load("xrLocateSpaces", found.locate_spaces);
    load("xrLocateSpacesKHR", found.locate_spaces_khr);
    // Without the functions every answer needs nothing is turned: the session hook is left out, so none ever starts.
    if (!found.create_reference_space || !found.destroy_space || !found.locate_views || !found.locate_space || !found.end_frame) found.create_session = nullptr;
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
    log("instance created for %s%s", info->applicationInfo.applicationName, found.create_session ? "" : "; a function is missing below: nothing is turned");
    if (!file) log("settings: HeadView.ini could not be read: off until it can be");
    {
        std::lock_guard pending_lock(pending_mutex);
        pending.reset();
    }
    eyes_path = eyes;
    check_schedule.reset();
    open_key_block();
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
        close_key_block();
    } else if (reason == DLL_PROCESS_DETACH) {
        log_queue.write_at_exit(log_file);  // the process ends: other threads may have died holding a lock
    }
    return TRUE;
}
