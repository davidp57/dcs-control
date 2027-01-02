// The built layer between this program as DCS (and Quad Views) above it, and this program as frame generation and the
// runtime below it:   head_view_harness <layer dll> <work dir>
// What has to hold: DCS gets the turned view everywhere alike, and below the layer nobody ever sees it. No headset, no
// runtime and no key of this PC is used; the keys come from this program through the app's shared memory block.
#include <windows.h>

#include <array>
#include <atomic>
#include <chrono>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <deque>
#include <filesystem>
#include <fstream>
#include <functional>
#include <iterator>
#include <map>
#include <mutex>
#include <string>
#include <thread>
#include <vector>

#include <openxr/openxr.h>
#include <openxr/openxr_loader_negotiation.h>

#include "dcsvr_head_keys.h"
#include "history.hpp"

namespace fs = std::filesystem;
using namespace head_view;

namespace {

int failures{};
void check(bool ok, const std::string& what, double got = 0) {
    std::printf("%s %s (%.6f)\n", ok ? "ok  " : "FAIL", what.c_str(), got);
    if (!ok) ++failures;
}

constexpr XrTime kFrame = 11'111'111;
Pose turned(double yaw, Vec3 p = {}, double pitch = 0) { return {yaw_rotation(yaw * kDegree) * pitch_rotation(pitch * kDegree), p}; }
double degrees(const Pose& a, const Pose& b) {
    const Quat q = conjugate(normalized(a.q)) * normalized(b.q);
    return 2 * std::atan2(length({q.x, q.y, q.z}), std::abs(q.w)) / kDegree;
}
double yaw_deg(const Pose& p) { return yaw_of(normalized(p.q)) / kDegree; }
bool close(const Pose& a, const Pose& b) { return degrees(a, b) < 2e-3 && length(a.p - b.p) < 1e-5; }
Pose from_xr(const XrPosef& p) { RawPose r; std::memcpy(r.v.data(), &p, sizeof p); return pose_of(r); }
XrPosef to_xr(const Pose& p) { const RawPose r = raw_of(p); XrPosef out; std::memcpy(&out, r.v.data(), sizeof out); return out; }
bool same(const XrPosef& a, const XrPosef& b) { return std::memcmp(&a, &b, sizeof a) == 0; }

// ---- The runtime below ------------------------------------------------------------------------------------------------
enum class Kind { local, stage, view, gaze, hand };
struct FakeSpace { Kind kind; Pose offset; };
const Pose kAhead = turned(30, {0, 0, -0.1}), kStage = turned(40, {1, -0.5, 2}), kGaze = turned(12), kHand = turned(-20, {0.2, 1, -0.4});
const std::array<Pose, 4> kEyes{turned(5, {-0.0315, 0, 0}), turned(-5, {0.0315, 0, 0}), turned(5, {-0.0315, 0, 0}), turned(-5, {0.0315, 0, 0})};  // canted, as some headsets; two are the focus views

struct Runtime {
    std::mutex mutex;
    std::function<Pose(XrTime)> head;
    bool tracked{true};
    bool restless{true};  // no two answers alike
    unsigned answers{}, locates{};
    std::uintptr_t handles{100};
    std::map<XrSpace, FakeSpace> spaces;
    std::map<XrAction, Kind> actions;
    std::deque<XrEventDataBuffer> events;
    const XrFrameEndInfo* asked_end{};  // the very struct that came down
    struct Ended { XrTime time; std::vector<std::vector<XrCompositionLayerProjectionView>> views; std::vector<XrCompositionLayerQuad> quads; } ended;
} runtime;

template <class Handle> Handle handle() { return reinterpret_cast<Handle>(++runtime.handles); }

Pose in_local(const FakeSpace& s, const Pose& head) {
    switch (s.kind) {
        case Kind::local: return s.offset;
        case Kind::stage: return kStage * s.offset;
        case Kind::view: return head * s.offset;
        case Kind::gaze: return head * kGaze;
        default: return kHand;
    }
}
Pose head_now(XrTime time) {
    const Pose head = runtime.head(time);
    return runtime.restless ? head * turned((++runtime.answers % 5) * 0.01) : head;
}
XrResult XRAPI_CALL rt_LocateSpace(XrSpace space, XrSpace base, XrTime time, XrSpaceLocation* out) {
    std::lock_guard lock(runtime.mutex);
    ++runtime.locates;
    if (!runtime.spaces.count(space) || !runtime.spaces.count(base)) return XR_ERROR_HANDLE_INVALID;
    const Pose head = head_now(time);
    out->pose = to_xr(inverse(in_local(runtime.spaces[base], head)) * in_local(runtime.spaces[space], head));
    out->locationFlags = runtime.tracked ? XR_SPACE_LOCATION_ORIENTATION_VALID_BIT | XR_SPACE_LOCATION_POSITION_VALID_BIT : 0;
    return XR_SUCCESS;
}
XrResult XRAPI_CALL rt_LocateSpaces(XrSession, const XrSpacesLocateInfo* info, XrSpaceLocations* out) {
    for (std::uint32_t i = 0; i < info->spaceCount; ++i) {
        XrSpaceLocation one{XR_TYPE_SPACE_LOCATION};
        rt_LocateSpace(info->spaces[i], info->baseSpace, info->time, &one);
        out->locations[i] = {one.locationFlags, one.pose};
    }
    return XR_SUCCESS;
}
XrResult XRAPI_CALL rt_LocateViews(XrSession, const XrViewLocateInfo* info, XrViewState* state, std::uint32_t capacity, std::uint32_t* count, XrView* views) {
    std::lock_guard lock(runtime.mutex);
    ++runtime.locates;
    const std::uint32_t all = info->viewConfigurationType == XR_VIEW_CONFIGURATION_TYPE_PRIMARY_STEREO ? 2 : 4;
    *count = all;
    if (capacity == 0) return XR_SUCCESS;
    if (capacity < all) return XR_ERROR_SIZE_INSUFFICIENT;
    const Pose head = head_now(info->displayTime), base = inverse(in_local(runtime.spaces[info->space], head));
    for (std::size_t i = 0; i < all; ++i) {
        views[i].pose = to_xr(base * head * kEyes[i]);
        views[i].fov = {-0.9f, 0.8f, 0.7f, -0.7f};
    }
    state->viewStateFlags = runtime.tracked ? XR_VIEW_STATE_ORIENTATION_VALID_BIT | XR_VIEW_STATE_POSITION_VALID_BIT : 0;
    return XR_SUCCESS;
}
XrResult XRAPI_CALL rt_CreateReferenceSpace(XrSession, const XrReferenceSpaceCreateInfo* info, XrSpace* space) {
    std::lock_guard lock(runtime.mutex);
    const Kind kind = info->referenceSpaceType == XR_REFERENCE_SPACE_TYPE_VIEW ? Kind::view : info->referenceSpaceType == XR_REFERENCE_SPACE_TYPE_STAGE ? Kind::stage : Kind::local;
    runtime.spaces[*space = handle<XrSpace>()] = {kind, from_xr(info->poseInReferenceSpace)};
    return XR_SUCCESS;
}
XrResult XRAPI_CALL rt_CreateActionSpace(XrSession, const XrActionSpaceCreateInfo* info, XrSpace* space) {
    std::lock_guard lock(runtime.mutex);
    runtime.spaces[*space = handle<XrSpace>()] = {runtime.actions[info->action], {}};
    return XR_SUCCESS;
}
XrResult XRAPI_CALL rt_CreateAction(XrActionSet, const XrActionCreateInfo*, XrAction* action) {
    if (*action == XR_NULL_HANDLE) *action = handle<XrAction>();  // else the test says which handle is used again
    return XR_SUCCESS;
}
XrResult XRAPI_CALL rt_LocateHandJointsEXT(XrHandTrackerEXT, const XrHandJointsLocateInfoEXT* info, XrHandJointLocationsEXT* out) {
    std::lock_guard lock(runtime.mutex);
    out->isActive = XR_TRUE;
    for (std::uint32_t i = 0; i < out->jointCount; ++i) {
        out->jointLocations[i].pose = to_xr(inverse(in_local(runtime.spaces[info->baseSpace], head_now(info->time))) * kHand);
        out->jointLocations[i].locationFlags = XR_SPACE_LOCATION_ORIENTATION_VALID_BIT | XR_SPACE_LOCATION_POSITION_VALID_BIT;
    }
    return XR_SUCCESS;
}
XrResult XRAPI_CALL rt_DestroySpace(XrSpace space) {
    std::lock_guard lock(runtime.mutex);
    return runtime.spaces.erase(space) ? XR_SUCCESS : XR_ERROR_HANDLE_INVALID;
}
XrResult XRAPI_CALL rt_StringToPath(XrInstance, const char* text, XrPath* path) {
    *path = std::hash<std::string>{}(text) | 1;
    return XR_SUCCESS;
}
XrResult XRAPI_CALL rt_SuggestInteractionProfileBindings(XrInstance, const XrInteractionProfileSuggestedBinding*) { return XR_SUCCESS; }
XrResult XRAPI_CALL rt_PollEvent(XrInstance, XrEventDataBuffer* event) {
    std::lock_guard lock(runtime.mutex);
    if (runtime.events.empty()) return XR_EVENT_UNAVAILABLE;
    *event = runtime.events.front();
    runtime.events.pop_front();
    return XR_SUCCESS;
}
XrResult XRAPI_CALL rt_EndFrame(XrSession, const XrFrameEndInfo* info) {
    runtime.asked_end = info;
    runtime.ended = {info->displayTime, {}, {}};
    for (std::uint32_t i = 0; i < info->layerCount; ++i) {
        if (info->layers[i]->type == XR_TYPE_COMPOSITION_LAYER_PROJECTION) {
            const auto& p = *reinterpret_cast<const XrCompositionLayerProjection*>(info->layers[i]);
            runtime.ended.views.emplace_back(p.views, p.views + p.viewCount);
        } else {
            runtime.ended.quads.push_back(*reinterpret_cast<const XrCompositionLayerQuad*>(info->layers[i]));
        }
    }
    return XR_SUCCESS;
}
XrResult XRAPI_CALL rt_CreateSession(XrInstance, const XrSessionCreateInfo*, XrSession* session) { *session = handle<XrSession>(); return XR_SUCCESS; }
XrResult XRAPI_CALL rt_DestroySession(XrSession) { return XR_SUCCESS; }
XrResult XRAPI_CALL rt_DestroyInstance(XrInstance) { return XR_SUCCESS; }
XrResult XRAPI_CALL rt_EnumerateInstanceExtensionProperties(const char*, std::uint32_t capacity, std::uint32_t* count, XrExtensionProperties* out) {
    *count = 1;
    if (capacity) strcpy_s(out[0].extensionName, "XR_KHR_D3D12_enable");
    return XR_SUCCESS;
}
XrResult XRAPI_CALL rt_GetInstanceProcAddr(XrInstance instance, const char* name, PFN_xrVoidFunction* function) {
    static const std::map<std::string, PFN_xrVoidFunction> all{
#define RT(fn) {"xr" #fn, reinterpret_cast<PFN_xrVoidFunction>(rt_##fn)}
        RT(LocateSpace), RT(LocateSpaces), RT(LocateViews), RT(CreateReferenceSpace), RT(CreateActionSpace), RT(CreateAction), RT(LocateHandJointsEXT), RT(DestroySpace), RT(StringToPath),
        RT(SuggestInteractionProfileBindings), RT(PollEvent), RT(EndFrame), RT(CreateSession), RT(DestroySession), RT(DestroyInstance),
        RT(EnumerateInstanceExtensionProperties)
#undef RT
    };
    const auto found = all.find(name);
    *function = nullptr;
    if (found == all.end() || (instance == XR_NULL_HANDLE && found->first != "xrEnumerateInstanceExtensionProperties")) return XR_ERROR_FUNCTION_UNSUPPORTED;
    *function = found->second;
    return XR_SUCCESS;
}
bool first_is_gone{};
XrResult XRAPI_CALL below_GetInstanceProcAddr(XrInstance instance, const char* name, PFN_xrVoidFunction* function) {
    return first_is_gone ? XR_ERROR_HANDLE_INVALID : rt_GetInstanceProcAddr(instance, name, function);
}
XrResult XRAPI_CALL rt_CreateApiLayerInstance(const XrInstanceCreateInfo*, const XrApiLayerCreateInfo*, XrInstance* instance) {
    *instance = handle<XrInstance>();
    return XR_SUCCESS;
}

// ---- DCS and frame generation above -----------------------------------------------------------------------------------
struct Flight {
    fs::path folder;
    HMODULE module{};
    PFN_xrGetInstanceProcAddr get{};
    PFN_xrCreateApiLayerInstance create{};
    XrInstance instance{};
    XrSession session{};
    XrSpace local{}, stage{}, view{}, view_ahead{}, gaze{}, hand{};
    XrTime now{1'000'000'000};

    template <class F> F function(const char* name) const {
        PFN_xrVoidFunction f{};
        if (XR_FAILED(get(instance, name, &f)) || !f) { check(false, std::string("the layer gives ") + name); std::exit(1); }
        return reinterpret_cast<F>(f);
    }
    XrSpace reference(XrReferenceSpaceType type, const Pose& offset = {}) const {
        XrReferenceSpaceCreateInfo info{XR_TYPE_REFERENCE_SPACE_CREATE_INFO};
        info.referenceSpaceType = type;
        info.poseInReferenceSpace = to_xr(offset);
        XrSpace space{};
        function<PFN_xrCreateReferenceSpace>("xrCreateReferenceSpace")(session, &info, &space);
        return space;
    }
    XrSpace action(Kind kind) const {
        const auto act = handle<XrAction>();
        runtime.actions[act] = kind;
        XrActionSuggestedBinding binding{act, 1};
        XrInteractionProfileSuggestedBinding suggested{XR_TYPE_INTERACTION_PROFILE_SUGGESTED_BINDING};
        rt_StringToPath(instance, kind == Kind::gaze ? "/interaction_profiles/ext/eye_gaze_interaction" : "/interaction_profiles/khr/simple_controller", &suggested.interactionProfile);
        suggested.countSuggestedBindings = 1;
        suggested.suggestedBindings = &binding;
        XrActionSpaceCreateInfo info{XR_TYPE_ACTION_SPACE_CREATE_INFO};
        info.action = act;
        info.poseInActionSpace.orientation.w = 1;
        XrSpace space{};
        // The gaze's space is made before its binding is suggested, the other one after: both orders are allowed.
        if (kind == Kind::gaze) function<PFN_xrCreateActionSpace>("xrCreateActionSpace")(session, &info, &space);
        function<PFN_xrSuggestInteractionProfileBindings>("xrSuggestInteractionProfileBindings")(instance, &suggested);
        if (kind != Kind::gaze) function<PFN_xrCreateActionSpace>("xrCreateActionSpace")(session, &info, &space);
        return space;
    }
    void ini(const std::string& text) const { std::ofstream(folder / "HeadView.ini", std::ios::binary) << text; }
    std::string log() const {
        std::ifstream file(folder / "HeadView.log", std::ios::binary);
        return {std::istreambuf_iterator<char>(file), {}};
    }

    // A copy of the DLL in a folder of its own, so each flight has its own ini, log and state.
    Flight(const fs::path& dll, const fs::path& work, const char* name, const std::string& text) : folder(work / name) {
        std::printf("-- %s\n", name);
        fs::remove_all(folder);
        fs::create_directories(folder);
        fs::copy_file(dll, folder / dll.filename());
        if (!text.empty()) ini(text);
runtime.head = [](XrTime) { return turned(0, {0, 1.2, 0}); };
        runtime.tracked = true;
        runtime.restless = false;
        runtime.events.clear();
        module = LoadLibraryW((folder / dll.filename()).c_str());
        const auto negotiate = module ? reinterpret_cast<PFN_xrNegotiateLoaderApiLayerInterface>(reinterpret_cast<void*>(GetProcAddress(module, "xrNegotiateLoaderApiLayerInterface"))) : nullptr;
        if (!negotiate) { std::printf("FAIL the layer cannot be loaded (%lu)\n", GetLastError()); std::exit(1); }
        XrNegotiateLoaderInfo loader{XR_LOADER_INTERFACE_STRUCT_LOADER_INFO, XR_LOADER_INFO_STRUCT_VERSION, sizeof(XrNegotiateLoaderInfo), 1, 1, XR_MAKE_VERSION(1, 0, 0), XR_MAKE_VERSION(1, 1, 0x3ff)};
        XrNegotiateApiLayerRequest request{};
        request.structType = XR_LOADER_INTERFACE_STRUCT_API_LAYER_REQUEST;
        request.structVersion = XR_API_LAYER_INFO_STRUCT_VERSION;
        request.structSize = sizeof request;
        check(negotiate(&loader, "XR_APILAYER_DCSVR_head_view", &request) == XR_SUCCESS, "negotiated");
        get = request.getInstanceProcAddr;
        create = request.createApiLayerInstance;
    }
    void start() {
        XrApiLayerNextInfo below{};
        below.structType = XR_LOADER_INTERFACE_STRUCT_API_LAYER_NEXT_INFO;
        below.structVersion = XR_API_LAYER_NEXT_INFO_STRUCT_VERSION;
        below.structSize = sizeof below;
        below.nextGetInstanceProcAddr = below_GetInstanceProcAddr;
        below.nextCreateApiLayerInstance = rt_CreateApiLayerInstance;
        XrApiLayerCreateInfo chain{};
        chain.structType = XR_LOADER_INTERFACE_STRUCT_API_LAYER_CREATE_INFO;
        chain.structVersion = XR_API_LAYER_CREATE_INFO_STRUCT_VERSION;
        chain.structSize = sizeof chain;
        chain.nextInfo = &below;
        XrInstanceCreateInfo info{XR_TYPE_INSTANCE_CREATE_INFO};
        strcpy_s(info.applicationInfo.applicationName, "DCS");
        check(create(&info, &chain, &instance) == XR_SUCCESS, "instance created");
        XrSessionCreateInfo session_info{XR_TYPE_SESSION_CREATE_INFO};
        function<PFN_xrCreateSession>("xrCreateSession")(instance, &session_info, &session);
        local = reference(XR_REFERENCE_SPACE_TYPE_LOCAL);
        stage = reference(XR_REFERENCE_SPACE_TYPE_STAGE);
        view = reference(XR_REFERENCE_SPACE_TYPE_VIEW);
        view_ahead = reference(XR_REFERENCE_SPACE_TYPE_VIEW, kAhead);
        gaze = action(Kind::gaze);
        hand = action(Kind::hand);
    }
    void finish() {
        for (const XrSpace space : {local, stage, view, view_ahead, gaze, hand}) function<PFN_xrDestroySpace>("xrDestroySpace")(space);
        function<PFN_xrDestroySession>("xrDestroySession")(session);
        check(runtime.spaces.empty(), "no space of the layer's own is left", static_cast<double>(runtime.spaces.size()));
        function<PFN_xrDestroyInstance>("xrDestroyInstance")(instance);
        // The worker holds the DLL until it has ended: then the folder can go, which the next run does.
        FreeLibrary(module);
    }

    std::vector<XrView> views(XrSpace base, XrTime time, std::uint32_t most = 2) const {
        XrViewLocateInfo info{XR_TYPE_VIEW_LOCATE_INFO};
        info.viewConfigurationType = most == 2 ? XR_VIEW_CONFIGURATION_TYPE_PRIMARY_STEREO : XR_VIEW_CONFIGURATION_TYPE_PRIMARY_QUAD_VARJO;
        info.displayTime = time;
        info.space = base;
        XrViewState state{XR_TYPE_VIEW_STATE};
        std::vector<XrView> v(most, XrView{XR_TYPE_VIEW});
        std::uint32_t count{};
        function<PFN_xrLocateViews>("xrLocateViews")(session, &info, &state, most, &count, v.data());
        return v;
    }
    XrSpaceLocation where(XrSpace space, XrSpace base, XrTime time) const {
        XrSpaceLocation l{XR_TYPE_SPACE_LOCATION};
        function<PFN_xrLocateSpace>("xrLocateSpace")(space, base, time, &l);
        return l;
    }
    Pose pose(XrSpace space, XrSpace base, XrTime time) const { return from_xr(where(space, base, time).pose); }
    // DCS hands in an image: these views in this space, a quad in the same space, and one fixed to the head.
    void end(XrSpace space, XrTime time, const std::vector<XrView>& drawn, const std::vector<XrSpace>& quad_spaces = {}, const Pose& quad_at = {}) const {
        std::vector<XrCompositionLayerProjectionView> v(drawn.size(), XrCompositionLayerProjectionView{XR_TYPE_COMPOSITION_LAYER_PROJECTION_VIEW});
        for (std::size_t i = 0; i < v.size(); ++i) {
            v[i].pose = drawn[i].pose;
            v[i].fov = drawn[i].fov;
            v[i].next = &v;  // stands for the depth: what hangs on a view goes down with it
        }
        XrCompositionLayerProjection projection{XR_TYPE_COMPOSITION_LAYER_PROJECTION};
        projection.space = space;
        projection.viewCount = static_cast<std::uint32_t>(v.size());
        projection.views = v.data();
        std::vector<XrCompositionLayerQuad> quads(quad_spaces.size(), XrCompositionLayerQuad{XR_TYPE_COMPOSITION_LAYER_QUAD});
        std::vector<const XrCompositionLayerBaseHeader*> layers{reinterpret_cast<const XrCompositionLayerBaseHeader*>(&projection)};
        for (std::size_t i = 0; i < quads.size(); ++i) {
            quads[i].space = quad_spaces[i];
            quads[i].pose = to_xr(quad_at);
            layers.push_back(reinterpret_cast<const XrCompositionLayerBaseHeader*>(&quads[i]));
        }
        XrFrameEndInfo info{XR_TYPE_FRAME_END_INFO};
        info.displayTime = time;
        info.layerCount = static_cast<std::uint32_t>(layers.size());
        info.layers = layers.data();
        check_quietly(function<PFN_xrEndFrame>("xrEndFrame")(session, &info) == XR_SUCCESS);
        passed_as_is = runtime.asked_end == &info;
        kept_next = true;
        for (const auto& one : runtime.ended.views)
            for (const auto& down : one) kept_next = kept_next && down.next == &v;
        kept_dcs = std::equal(v.begin(), v.end(), drawn.begin(), [](const auto& a, const auto& b) { return same(a.pose, b.pose); });
    }
    static void check_quietly(bool ok) { if (!ok) check(false, "xrEndFrame"); }
    mutable bool passed_as_is{}, kept_next{}, kept_dcs{};
    void fly(int frames) { for (int i = 0; i < frames; ++i) views(local, now += kFrame); }
    // Frames until the log says so: the worker reads the ini and writes the log when it gets to it.
    bool says(const std::string& text) {
        for (const auto until = std::chrono::steady_clock::now() + std::chrono::seconds(20); std::chrono::steady_clock::now() < until; Sleep(5)) {
            fly(1);
            if (log().find(text) != std::string::npos) return true;
        }
        return false;
    }
};

// The app's side of the key block of this process.
struct App {
    HANDLE mapping{};
    dcsvr_head_keys::Block* block{};
    App() {
        mapping = CreateFileMappingW(INVALID_HANDLE_VALUE, nullptr, PAGE_READWRITE, 0, sizeof(dcsvr_head_keys::Block),
            (dcsvr_head_keys::block_name_start + std::to_wstring(GetCurrentProcessId())).c_str());
        block = static_cast<dcsvr_head_keys::Block*>(MapViewOfFile(mapping, FILE_MAP_WRITE, 0, 0, sizeof(dcsvr_head_keys::Block)));
        block->version = dcsvr_head_keys::kVersion;
        block->size = sizeof *block;
        block->writerPid = GetCurrentProcessId();
        ++block->generation;
        ++block->beat;
        block->magic = dcsvr_head_keys::kMagic;
    }
    ~App() {
        *block = {};
        UnmapViewOfFile(block);
        CloseHandle(mapping);
    }
    void press(std::uint32_t action) { ++block->beat; ++block->presses[action]; }
    void hold(std::uint32_t action, bool down) { ++block->beat; block->held[action] = down; }
};
namespace action = dcsvr_head_keys::action;

const std::string kPivot = "[Pivot]\r\nEnabled=1\r\nActiveAtStart=1\r\nYawMultiplier=2\r\nYawDeadzone=10\r\nYawMaxExtra=0\r\nPitchMultiplier=1\r\nRampSeconds=0.2\r\n";
const std::string kView = "[SnapView1]\r\nName=Left MFD\r\nYaw=-60\r\nPitch=-20\r\nForwardCm=10\r\nTransitionSeconds=0.2\r\n";
const std::string kHeldView = "[SnapView2]\r\nYaw=90\r\nTransitionSeconds=0.1\r\nHold=1\r\n";

// The head of these flights: it looks around and sways.
Pose moving(XrTime t) {
    const double s = static_cast<double>(t) * 1e-9;
    return turned(50 * std::sin(s * 2), {0.05 * std::sin(s * 3), 1.2 + 0.02 * std::sin(s * 5), 0.03 * std::cos(s * 2)}, 10 * std::sin(s * 1.3));
}

void before_the_instance(const fs::path& dll, const fs::path& work) {
    Flight f(dll, work, "before the instance", kPivot);
    PFN_xrVoidFunction function{};
    check(f.get(XR_NULL_HANDLE, "xrEnumerateInstanceExtensionProperties", &function) == XR_SUCCESS && function, "the extension list is given before the instance");
    std::uint32_t count{};
    XrExtensionProperties extension{XR_TYPE_EXTENSION_PROPERTIES};
    if (function) reinterpret_cast<PFN_xrEnumerateInstanceExtensionProperties>(function)(nullptr, 1, &count, &extension);
    check(count == 1 && std::strcmp(extension.extensionName, "XR_KHR_D3D12_enable") == 0, "and it is the runtime's");
    function = reinterpret_cast<PFN_xrVoidFunction>(rt_EndFrame);
    check(f.get(XR_NULL_HANDLE, "xrCreateInstance", &function) == XR_ERROR_FUNCTION_UNSUPPORTED && !function, "nothing else is");
    f.start();
    f.finish();
}

// Quad Views makes an instance to ask its questions, and destroys it before DCS's own.
void second_instance(const fs::path& dll, const fs::path& work) {
    Flight f(dll, work, "second instance", kPivot);
    f.start();
    LoadLibraryW((f.folder / dll.filename()).c_str());  // each finish() lets go of one
    f.finish();
    first_is_gone = true;
    PFN_xrVoidFunction function{};
    check(f.get(XR_NULL_HANDLE, "xrEnumerateInstanceExtensionProperties", &function) == XR_SUCCESS && function, "between two instances the runtime answers, not what was below the first");
    first_is_gone = false;
    f.start();
    runtime.head = [](XrTime) { return turned(30, {0, 1.2, 0}); };
    f.fly(100);
    check(std::abs(yaw_deg(f.pose(f.view, f.local, f.now)) - 50) < 0.01, "the second one turns too", yaw_deg(f.pose(f.view, f.local, f.now)));
    f.finish();
}

// A helper's instance comes and goes while DCS flies.
void beside_a_session(const fs::path& dll, const fs::path& work) {
    Flight f(dll, work, "an instance beside the session", kPivot);
    f.start();
    runtime.head = [](XrTime) { return turned(30, {0, 1.2, 0}); };
    f.fly(100);
    XrApiLayerNextInfo below{};
    below.nextGetInstanceProcAddr = [](XrInstance, const char*, PFN_xrVoidFunction* function) -> XrResult { *function = nullptr; return XR_ERROR_HANDLE_INVALID; };
    below.nextCreateApiLayerInstance = rt_CreateApiLayerInstance;
    XrApiLayerCreateInfo chain{};
    chain.nextInfo = &below;
    XrInstanceCreateInfo info{XR_TYPE_INSTANCE_CREATE_INFO};
    XrInstance other{};
    check(f.create(&info, &chain, &other) == XR_SUCCESS, "it is made");
    PFN_xrVoidFunction function{};
    check(f.get(other, "xrLocateViews", &function) == XR_ERROR_HANDLE_INVALID, "it gets what is below it, not this layer");
    f.fly(10);
    check(std::abs(yaw_deg(f.pose(f.view, f.local, f.now)) - 50) < 0.01, "and the flight goes on", yaw_deg(f.pose(f.view, f.local, f.now)));
    f.finish();
}

// The bridge gives the eye gaze, which the runtime's own list does not have.
void eye_tracker_bridge(const fs::path& dll, const fs::path& work) {
    Flight f(dll, work, "eye-tracker bridge", kPivot);
    const fs::path file = f.folder / "XR_APILAYER_mbucchia_eye_trackers.dll";
    fs::copy_file(dll, file);
    const HMODULE bridge = LoadLibraryW(file.c_str());
    PFN_xrVoidFunction function{};
    check(bridge && f.get(XR_NULL_HANDLE, "xrEnumerateInstanceExtensionProperties", &function) == XR_SUCCESS && function, "the extension list is given with a bridge loaded");
    const auto enumerate = reinterpret_cast<PFN_xrEnumerateInstanceExtensionProperties>(function);
    std::uint32_t count{};
    std::array<XrExtensionProperties, 2> list;
    list.fill({XR_TYPE_EXTENSION_PROPERTIES});
    check(enumerate(nullptr, 0, &count, nullptr) == XR_SUCCESS && count == 2 && enumerate(nullptr, 1, &count, list.data()) == XR_ERROR_SIZE_INSUFFICIENT &&
        enumerate(nullptr, 2, &count, list.data()) == XR_SUCCESS && std::strcmp(list[0].extensionName, "XR_KHR_D3D12_enable") == 0 &&
        std::strcmp(list[1].extensionName, XR_EXT_EYE_GAZE_INTERACTION_EXTENSION_NAME) == 0, "the runtime's, and the bridge's eye gaze");
    FreeLibrary(bridge);
    f.start();
    f.finish();
}

void pass_through(const fs::path& dll, const fs::path& work) {
    for (const std::string& text : {std::string("[Pivot]\r\nEnabled=0\r\nActiveAtStart=1\r\n"), std::string()}) {
        Flight f(dll, work, text.empty() ? "no ini" : "off", text);
        f.start();
        App app;
        runtime.head = moving;
        bool same_views = true, same_spaces = true, as_is = true;
        runtime.locates = 0;
        for (int i = 0; i < 50; ++i) {
            f.now += kFrame;
            if (i % 10 == 0)
                for (std::uint32_t a = 0; a < dcsvr_head_keys::kActions; ++a) app.press(a);
            const Pose head = moving(f.now);
            const auto views = f.views(f.stage, f.now, 4);
            for (std::size_t eye = 0; eye < 4; ++eye) same_views = same_views && same(views[eye].pose, to_xr(inverse(kStage * Pose{}) * head * kEyes[eye]));
            same_spaces = same_spaces && same(f.where(f.view, f.local, f.now).pose, to_xr(inverse(Pose{}) * (head * Pose{})));
            f.end(f.stage, f.now, views, {f.local});
            as_is = as_is && f.passed_as_is;
        }
        check(same_views && same_spaces, "every answer is the runtime's, bit for bit");
        check(as_is, "and every image goes down as DCS gave it, the struct itself");
        check(runtime.locates == 100, "the runtime is asked nothing more", runtime.locates);
        f.finish();
    }
}

// On but with nothing to add: still the runtime's answers.
void waiting(const fs::path& dll, const fs::path& work) {
    Flight f(dll, work, "waiting for a key", kView);
    f.start();
    runtime.head = moving;
    bool same_views = true, as_is = true;
    runtime.locates = 0;
    for (int i = 0; i < 50; ++i) {
        f.now += kFrame;
        const auto views = f.views(f.stage, f.now);
        same_views = same_views && same(views[0].pose, to_xr(inverse(kStage * Pose{}) * moving(f.now) * kEyes[0]));
        f.end(f.stage, f.now, views);
        as_is = as_is && f.passed_as_is;
    }
    check(same_views && as_is && runtime.locates == 50, "until a view is asked for nothing is touched", runtime.locates);
    f.finish();
}

// The pivot, flown: everything DCS asks about one time tells of one turned head, and below the layer only the real one is seen.
void one_turned_head(const fs::path& dll, const fs::path& work) {
    Flight f(dll, work, "one turned head", kPivot + "PitchMultiplier=1\r\n" + kView);
    f.start();
    runtime.head = moving;
    runtime.restless = true;
    bool repeated = true, eyes = true, offset = true, stage = true, untouched = true, gaze = true, hand = true, together = true, joints = true, fov = true;
    double most = 0;
    for (int i = 0; i < 400; ++i) {
        const XrTime t = f.now += kFrame;
        const auto views = f.views(f.local, t, 4);
        const Pose head = f.pose(f.view, f.local, t);
        most = (std::max)(most, degrees(head, moving(t)));
        // Two answers of the runtime are 0.04 degrees apart at most, and so are these; within that everything fits.
        const auto fits = [](const Pose& a, const Pose& b) { return degrees(a, b) < 0.09 && length(a.p - b.p) < 2e-3; };
        const auto again = f.views(f.local, t, 4);
        const auto in_stage = f.views(f.stage, t);
        const auto in_view = f.views(f.view, t);
        for (std::size_t eye = 0; eye < 4; ++eye) {
            repeated = repeated && fits(from_xr(views[eye].pose), from_xr(again[eye].pose));
            eyes = eyes && fits(from_xr(views[eye].pose), head * kEyes[eye]);
            fov = fov && views[eye].fov.angleLeft == -0.9f;
        }
        for (std::size_t eye = 0; eye < 2; ++eye) {
            stage = stage && fits(from_xr(in_stage[eye].pose), inverse(kStage) * head * kEyes[eye]);
            untouched = untouched && close(from_xr(in_view[eye].pose), kEyes[eye]);
        }
        offset = offset && fits(f.pose(f.view_ahead, f.local, t), head * kAhead) && close(f.pose(f.view_ahead, f.view, t), kAhead);
        gaze = gaze && close(f.pose(f.gaze, f.view, t), kGaze) && close(f.pose(f.view, f.gaze, t), inverse(kGaze)) && fits(f.pose(f.gaze, f.local, t), head * kGaze);
        hand = hand && fits(f.pose(f.hand, f.view_ahead, t), inverse(head * kAhead) * kHand) && close(f.pose(f.hand, f.local, t), kHand);

        std::array<XrSpace, 3> asked{f.view_ahead, f.hand, f.gaze};
        std::array<XrSpaceLocationData, 3> data{};
        XrSpacesLocateInfo info{XR_TYPE_SPACES_LOCATE_INFO};
        info.baseSpace = f.stage;
        info.time = t;
        info.spaceCount = 3;
        info.spaces = asked.data();
        XrSpaceLocations locations{XR_TYPE_SPACE_LOCATIONS};
        locations.locationCount = 3;
        locations.locations = data.data();
        f.function<PFN_xrLocateSpaces>("xrLocateSpaces")(f.session, &info, &locations);
        for (std::size_t k = 0; k < 3; ++k) together = together && fits(from_xr(data[k].pose), f.pose(asked[k], f.stage, t));

        XrHandJointsLocateInfoEXT hands{XR_TYPE_HAND_JOINTS_LOCATE_INFO_EXT};
        hands.time = t;
        std::array<XrHandJointLocationEXT, 2> joint{};
        XrHandJointLocationsEXT joint_out{XR_TYPE_HAND_JOINT_LOCATIONS_EXT};
        joint_out.jointCount = 2;
        joint_out.jointLocations = joint.data();
        hands.baseSpace = f.view_ahead;
        f.function<PFN_xrLocateHandJointsEXT>("xrLocateHandJointsEXT")(handle<XrHandTrackerEXT>(), &hands, &joint_out);
        joints = joints && fits(from_xr(joint[1].pose), inverse(head * kAhead) * kHand);
    }
    check(most > 30, "the view is turned", most);
    check(repeated, "the same time, the same head");
    check(eyes && fov, "the four views, each eye where it is in the head");
    check(stage, "in another space");
    check(offset, "a VIEW space with an offset");
    check(untouched && gaze, "the eyes in the head and the gaze in the head as the runtime says");
    check(hand && joints, "hands stay where they are in the room");
    check(together, "xrLocateSpaces says the same");
    f.finish();
}

// The rule of this layer: what goes down in xrEndFrame is the real head, for each image its own, whatever is on its way.
void real_head_below(const fs::path& dll, const fs::path& work) {
    for (const std::uint32_t count : {2u, 4u}) {
        Flight f(dll, work, count == 4 ? "the real head below, four views" : "the real head below", kPivot + kView);
        f.start();
        App app;
        runtime.head = moving;
        runtime.restless = true;
        struct Drawn { XrTime time; std::vector<XrView> views; XrSpace space; Pose head; };
        std::deque<Drawn> on_the_way;
        bool exact = true, turned_up = false, next_kept = true, dcs_kept = true, quad_back = true, quad_head = true, fov = true;
        double worst = 0;
        for (int i = 0; i < 600; ++i) {
            const XrTime t = f.now += kFrame;
            if (i == 200 || i == 320 || i == 330 || i == 450) app.press(action::snap_view_1);
            if (i == 380) app.press(action::set_origin);
            if (i == 500 || i == 540) app.press(action::pivot);
            const XrSpace space = i / 50 % 2 ? f.stage : f.local;
            on_the_way.push_back({t, f.views(space, t, count), space, f.pose(f.view, space, t)});
            f.views(f.local, t + 3 * kFrame);  // somebody looks ahead
            if (on_the_way.size() < 4) continue;
            const Drawn image = on_the_way.front();
            on_the_way.pop_front();
            const Pose panel{image.head.q, image.head.p + rotate(image.head.q, {0, -0.1, -1})};  // DCS puts it before the turned head
            f.end(image.space, image.time, image.views, {image.space, f.view}, panel);
            const Pose base = image.space == f.stage ? kStage : Pose{};
            const Pose real = inverse(base) * moving(image.time);
            const auto& down = runtime.ended.views.at(0);
            exact = exact && down.size() == count;
            for (std::size_t eye = 0; eye < down.size(); ++eye) {
                worst = (std::max)(worst, degrees(from_xr(down[eye].pose), real * kEyes[eye]));
                exact = exact && length(from_xr(down[eye].pose).p - (real * kEyes[eye]).p) < 1e-4;
                turned_up = turned_up || degrees(from_xr(image.views[eye].pose), real * kEyes[eye]) > 40;
                fov = fov && down[eye].fov.angleLeft == image.views[eye].fov.angleLeft;
            }
            next_kept = next_kept && f.kept_next;
            dcs_kept = dcs_kept && f.kept_dcs;
            quad_back = quad_back && degrees(from_xr(runtime.ended.quads.at(0).pose), real) < 0.1 &&
                length(from_xr(runtime.ended.quads[0].pose).p - (real.p + rotate(real.q, {0, -0.1, -1}))) < 3e-3;
            quad_head = quad_head && same(runtime.ended.quads.at(1).pose, to_xr(panel));
        }
        check(turned_up, "DCS draws the turned view");
        // The runtime's own unrest is 0.04 degrees: no turned view was ever seen below.
        check(exact && worst < 0.05, "every image goes down with the real head of its own time", worst);
        check(next_kept && fov, "with its field of view and its depth");
        check(dcs_kept, "DCS's own structs are not written to");
        check(quad_back && quad_head, "a panel DCS put before the turned head is before the real one; one fixed to the head stays");
        check(f.log().find("belongs to no display time") == std::string::npos, "none was unknown");
        f.finish();
    }
}

// A pose handed back as it was given is the runtime's to the bit, and a layer above may move the eyes a little.
void to_the_bit(const fs::path& dll, const fs::path& work) {
    Flight f(dll, work, "to the bit", kPivot);
    f.start();
    runtime.head = moving;
    f.fly(20);
    const XrTime t = f.now += kFrame;
    auto views = f.views(f.stage, t);
    f.fly(2);
    f.end(f.stage, f.now, views);  // DCS names another time than it drew for
    bool bits = true;
    for (std::size_t eye = 0; eye < 2; ++eye) bits = bits && same(runtime.ended.views[0][eye].pose, to_xr(inverse(kStage * Pose{}) * moving(t) * kEyes[eye]));
    check(bits && degrees(from_xr(views[0].pose), inverse(kStage) * moving(t) * kEyes[0]) > 15, "given back as it was given: the runtime's own pose, bit for bit");
    const Pose moved{from_xr(views[0].pose).q, from_xr(views[0].pose).p + rotate(from_xr(views[0].pose).q, {0.004, 0, 0})};
    views[0].pose = to_xr(moved);
    f.end(f.stage, t, views);
    check(close(from_xr(runtime.ended.views[0][0].pose), inverse(kStage) * moving(t) * kEyes[0] * Pose{{}, {0.004, 0, 0}}), "an eye moved above the layer keeps that move");
    // Views located in a VIEW space are not turned, and go down as they are.
    const auto in_head = f.views(f.view, t);
    f.end(f.view, t, in_head);
    check(f.passed_as_is, "views relative to the head go down as they are");
    f.end(f.local, t + 1000 * kFrame, in_head);
    check(f.passed_as_is && f.says("belongs to no display time"), "an image of no known time too, and the log says it");
    f.finish();
}

void keys_and_settings(const fs::path& dll, const fs::path& work) {
    Flight f(dll, work, "keys and settings", kPivot + kView + kHeldView);
    f.start();
    App app;
    runtime.head = [](XrTime) { return turned(-20, {0, 1.2, 0}); };
    f.fly(100);
    const auto yaw = [&] { return yaw_deg(f.pose(f.view, f.local, f.now)); };
    const auto at = [&](double want, const char* what) { check(std::abs(yaw() - want) < 0.05, what, yaw()); };
    at(-30, "the pivot is on from the start");
    app.press(action::pivot);
    f.fly(100);
    at(-20, "its key turns it off");
    app.hold(action::pivot_hold, true);
    for (int i = 0; i < 100; ++i) { ++app.block->beat; f.fly(1); }
    at(-30, "held, the other key turns it on");
    app.hold(action::pivot_hold, false);
    f.fly(100);
    at(-20, "and off when it is let go");
    app.press(action::snap_view_1);
    f.fly(1);
    check(yaw() < -18 && yaw() > -25, "a snap view starts from there", yaw());
    f.fly(60);
    at(60, "to the left is to the left");
    app.hold(action::snap_view_1 + 1, true);
    for (int i = 0; i < 60; ++i) { ++app.block->beat; f.fly(1); }
    at(-90, "a held one takes over");
    check(f.says("snap view 1 Left MFD"), "the log has its name");
    for (const ULONGLONG until = GetTickCount64() + 700; GetTickCount64() < until; Sleep(10)) f.fly(1);  // the app is gone, its key still down
    f.fly(60);
    at(-20, "an app that is gone holds no key");
    app.hold(action::snap_view_1 + 1, false);
    f.fly(1);

    f.ini("[Pivot]\r\nEnabled=1\r\nActiveAtStart=1\r\nYawMultiplier=3\r\nYawDeadzone=15\r\n");
    check(f.says("Yaw x3 after 15"), "the file is read again in flight");
    f.fly(100);
    at(-20, "a new number does not switch the pivot on");
    app.press(action::pivot);
    f.fly(100);
    at(-30, "the key does, with the new numbers");
    f.ini("[Pivot]\r\nEnabled=0\r\n");
    check(f.says("Enabled=0"), "switched off in the app");
    f.fly(100);
    at(-20, "the view goes back to the head");
    Sleep(1100);
    f.fly(1);
    runtime.locates = 0;
    const auto views = f.views(f.local, f.now += kFrame);
    f.end(f.local, f.now, views);
    check(runtime.locates == 1 && f.passed_as_is, "and the layer out of the way", runtime.locates);

    // An origin set before is gone with it, and does not come up where the pilot looks now.
    f.ini(kPivot);
    check(f.says("settings: pivot on"), "on again");
    app.press(action::set_origin);
    f.fly(100);
    at(-20, "with an origin");
    f.ini("");
    check(f.says("Enabled=0 ActiveAtStart=0 Yaw x1.5"), "off");
    Sleep(1100);
    f.fly(1);
    app.press(action::set_origin);
    f.fly(1);
    f.ini(kPivot + "RampSeconds=0.2\r\nSmoothing=0.21\r\n");
    check(f.says("Smoothing=0.21"), "and on");
    f.fly(100);
    at(-30, "ahead is the headset's own");
    f.finish();
}

void recentre_and_loss(const fs::path& dll, const fs::path& work) {
    Flight f(dll, work, "recentre and loss", kPivot + "ApplyToSnapViews=0\r\n");
    f.start();
    App app;
    const Pose seat = turned(35, {0.4, 1.1, -0.3});
    runtime.head = [=](XrTime) { return seat; };
    f.fly(60);
    app.press(action::set_origin);
    f.fly(60);
    check(degrees(f.pose(f.view, f.local, f.now), seat) < 0.01, "the origin is where the head looks", degrees(f.pose(f.view, f.local, f.now), seat));
    // From `change` on the runtime's LOCAL is where the head was. An image from before is still on its way, and one for a
    // time after it was already asked for.
    const XrTime change = f.now + 2 * kFrame + 1;
    runtime.head = [=](XrTime t) { return t < change ? seat * turned(20) : turned(20); };
    const auto early = f.views(f.local, f.now + 3 * kFrame);
    f.fly(1);
    XrEventDataReferenceSpaceChangePending event{XR_TYPE_EVENT_DATA_REFERENCE_SPACE_CHANGE_PENDING};
    event.session = f.session;
    event.referenceSpaceType = XR_REFERENCE_SPACE_TYPE_LOCAL;
    event.changeTime = change;
    XrEventDataBuffer buffer{XR_TYPE_EVENT_DATA_BUFFER};
    std::memcpy(&buffer, &event, sizeof event);
    runtime.events.push_back(buffer);
    buffer = {XR_TYPE_EVENT_DATA_BUFFER};
    f.function<PFN_xrPollEvent>("xrPollEvent")(f.instance, &buffer);
    check(buffer.type == XR_TYPE_EVENT_DATA_REFERENCE_SPACE_CHANGE_PENDING, "DCS gets the event");
    f.end(f.local, f.now + 2 * kFrame, early);
    check(degrees(from_xr(runtime.ended.views[0][0].pose), turned(20) * kEyes[0]) < 0.01, "an image asked for before the event is given back right", degrees(from_xr(runtime.ended.views[0][0].pose), turned(20) * kEyes[0]));
    f.fly(100);
    check(std::abs(yaw_deg(f.pose(f.view, f.local, f.now)) - 30) < 0.05, "after it the pivot counts from the new ahead", yaw_deg(f.pose(f.view, f.local, f.now)));
    check(length(f.pose(f.view, f.local, f.now).p) < 1e-3, "and turns about the new seat", length(f.pose(f.view, f.local, f.now).p));

    runtime.tracked = false;
    f.now += kFrame;
    check(same(f.views(f.local, f.now)[0].pose, to_xr(inverse(Pose{}) * turned(20) * kEyes[0])), "a lost head: the runtime's answer");
    f.end(f.local, f.now, f.views(f.local, f.now));
    check(f.passed_as_is, "and its image as it is");
    runtime.tracked = true;
    f.fly(1);
    check(std::abs(yaw_deg(f.pose(f.view, f.local, f.now)) - 30) < 0.5, "found again the view goes on", yaw_deg(f.pose(f.view, f.local, f.now)));
    f.finish();
}

// DCS's simulation and its render thread, the one asking ahead while the other hands in images.
void two_threads(const fs::path& dll, const fs::path& work) {
    Flight f(dll, work, "two threads", kPivot);
    f.start();
    runtime.head = moving;
    std::atomic<XrTime> shown{f.now}, asked{f.now};
    std::atomic<bool> done{};
    std::atomic<int> wrong{};
    std::thread ahead([&] {
        while (!done) {
            const XrTime t = shown + 2 * kFrame;
            const Pose a = f.pose(f.view, f.local, t), b = f.pose(f.view, f.local, t);
            if (!close(a, b)) ++wrong;
            asked = t;
        }
    });
    for (int i = 0; i < 3000; ++i) {
        const XrTime t = shown += kFrame;
        while (t - asked > 50 * kFrame) std::this_thread::yield();  // a time is forgotten after some hundred others
        const auto views = f.views(f.local, t);
        if (!close(from_xr(views[0].pose), f.pose(f.view, f.local, t) * kEyes[0])) ++wrong;
        f.end(f.local, t, views);
        if (!same(runtime.ended.views[0][1].pose, to_xr(inverse(Pose{}) * moving(t) * kEyes[1]))) ++wrong;
    }
    done = true;
    ahead.join();
    check(wrong == 0, "every time has one head, and every image its real one", wrong);
    f.finish();
}

}  // namespace

// The layer looks for a loaded module with this export: here it is the test.
extern "C" __declspec(dllexport) XRAPI_ATTR XrResult XRAPI_CALL xrNegotiateLoaderRuntimeInterface(const XrNegotiateLoaderInfo* loader, XrNegotiateRuntimeRequest* request) {
    if (!loader || loader->structType != XR_LOADER_INTERFACE_STRUCT_LOADER_INFO || request->structType != XR_LOADER_INTERFACE_STRUCT_RUNTIME_REQUEST ||
        request->structSize != sizeof *request) return XR_ERROR_INITIALIZATION_FAILED;
    request->runtimeInterfaceVersion = XR_CURRENT_LOADER_RUNTIME_VERSION;
    request->runtimeApiVersion = XR_CURRENT_API_VERSION;
    request->getInstanceProcAddr = rt_GetInstanceProcAddr;
    return XR_SUCCESS;
}

int wmain(int count, wchar_t** arguments) {
    if (count < 3) { std::printf("head_view_harness <layer dll> <work dir>\n"); return 1; }
    const fs::path dll = fs::absolute(arguments[1]), work = fs::absolute(arguments[2]);
    before_the_instance(dll, work);
    second_instance(dll, work);
    beside_a_session(dll, work);
    eye_tracker_bridge(dll, work);
    pass_through(dll, work);
    waiting(dll, work);
    one_turned_head(dll, work);
    real_head_below(dll, work);
    to_the_bit(dll, work);
    keys_and_settings(dll, work);
    recentre_and_loss(dll, work);
    two_threads(dll, work);
    std::printf(failures ? "%d failed\n" : "all passed\n", failures);
    return failures ? 1 : 0;
}
