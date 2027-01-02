// The built layer between this program as DCS and frame generation above it, and this program as the runtime below it:
//   head_smoothing_harness <layer dll> <work dir>
// The fake runtime's head trembles, and no two of its answers for one display time are quite alike, as a real one's
// prediction. No headset, no runtime and no key of this PC is used.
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

#include "../../tests/native/fake_keys.h"
#include "../pupil_shift/dcsvr_flight_keys.h"
#include "one_euro.hpp"

namespace fs = std::filesystem;
using namespace head_smoothing;

namespace {

int failures{};
void check(bool ok, const std::string& what, double got = 0) {
    std::printf("%s %s (%.6f)\n", ok ? "ok  " : "FAIL", what.c_str(), got);
    if (!ok) ++failures;
}

constexpr float kDegree = 0.01745329f;
constexpr XrTime kFrame = 11'111'111;
Pose turned(double yaw, Vec3 p = {}) {
    const float half = static_cast<float>(yaw) * kDegree / 2;
    return {{0, std::sin(half), 0, std::cos(half)}, p};
}
float degrees(const Pose& a, const Pose& b) { return angle_between(normalized(a.q), normalized(b.q)) / kDegree; }
float metres(const Pose& a, const Pose& b) { return length(a.p - b.p); }
bool close(const Pose& a, const Pose& b) { return degrees(a, b) < 2e-3f && metres(a, b) < 1e-5f; }
Pose from_xr(const XrPosef& p) { return {{p.orientation.x, p.orientation.y, p.orientation.z, p.orientation.w}, {p.position.x, p.position.y, p.position.z}}; }
XrPosef to_xr(const Pose& p) { return {{p.q.x, p.q.y, p.q.z, p.q.w}, {p.p.x, p.p.y, p.p.z}}; }
bool same(const XrPosef& a, const XrPosef& b) { return std::memcmp(&a, &b, sizeof a) == 0; }

// ---- The runtime below ------------------------------------------------------------------------------------------------
enum class Kind { local, stage, view, gaze, hand };
struct FakeSpace { Kind kind; Pose offset; };
const Pose kStage = turned(40, {1, -0.5f, 2}), kGaze = turned(12), kHand = turned(-20, {0.2f, 1, -0.4f});
const std::array<Pose, 2> kEyes{turned(5, {-0.0315f, 0, 0}), turned(-5, {0.0315f, 0, 0})};  // canted, as some headsets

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
    const XrFrameEndInfo* ended{};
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
    *count = 2;
    if (capacity == 0) return XR_SUCCESS;
    if (capacity < 2) return XR_ERROR_SIZE_INSUFFICIENT;
    const Pose head = head_now(info->displayTime), base = inverse(in_local(runtime.spaces[info->space], head));
    for (std::size_t i = 0; i < 2; ++i) {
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
    runtime.ended = info;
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
    void ini(const std::string& text) const { std::ofstream(folder / "HeadSmoothing.ini", std::ios::binary) << text; }
    std::string log() const {
        std::ifstream file(folder / "HeadSmoothing.log", std::ios::binary);
        return {std::istreambuf_iterator<char>(file), {}};
    }

    // A copy of the DLL in a folder of its own, so each flight has its own ini, log and state.
    Flight(const fs::path& dll, const fs::path& work, const char* name, const std::string& text, const wchar_t* key = nullptr) : folder(work / name) {
        std::printf("-- %s\n", name);
        fs::remove_all(folder);
        fs::create_directories(folder);
        fs::copy_file(dll, folder / dll.filename());
        if (!text.empty()) ini(text);
        SetEnvironmentVariableW(L"DCSVR_SMOOTH_HOTKEY", key);
        runtime.head = [](XrTime t) { const double s = std::sin(static_cast<double>(t) * 1e-9 * 6.2831853 * 6); return turned(0.1 * s, {static_cast<float>(0.0003 * s), 1.2f, 0}); };
        runtime.tracked = runtime.restless = true;
        runtime.events.clear();
        module = LoadLibraryW((folder / dll.filename()).c_str());
        const auto negotiate = module ? reinterpret_cast<PFN_xrNegotiateLoaderApiLayerInterface>(reinterpret_cast<void*>(GetProcAddress(module, "xrNegotiateLoaderApiLayerInterface"))) : nullptr;
        if (!negotiate) { std::printf("FAIL the layer cannot be loaded (%lu)\n", GetLastError()); std::exit(1); }
        XrNegotiateLoaderInfo loader{XR_LOADER_INTERFACE_STRUCT_LOADER_INFO, XR_LOADER_INFO_STRUCT_VERSION, sizeof(XrNegotiateLoaderInfo), 1, 1, XR_MAKE_VERSION(1, 0, 0), XR_MAKE_VERSION(1, 1, 0x3ff)};
        XrNegotiateApiLayerRequest request{};
        request.structType = XR_LOADER_INTERFACE_STRUCT_API_LAYER_REQUEST;
        request.structVersion = XR_API_LAYER_INFO_STRUCT_VERSION;
        request.structSize = sizeof request;
        check(negotiate(&loader, "XR_APILAYER_DCSVR_head_smoothing", &request) == XR_SUCCESS, "negotiated");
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
        view_ahead = reference(XR_REFERENCE_SPACE_TYPE_VIEW, turned(30, {0, 0, -0.1f}));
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

    std::array<XrView, 2> views(XrSpace base, XrTime time) const {
        XrViewLocateInfo info{XR_TYPE_VIEW_LOCATE_INFO};
        info.viewConfigurationType = XR_VIEW_CONFIGURATION_TYPE_PRIMARY_STEREO;
        info.displayTime = time;
        info.space = base;
        XrViewState state{XR_TYPE_VIEW_STATE};
        std::array<XrView, 2> v;
        v.fill({XR_TYPE_VIEW});
        std::uint32_t count{};
        function<PFN_xrLocateViews>("xrLocateViews")(session, &info, &state, 2, &count, v.data());
        return v;
    }
    XrSpaceLocation where(XrSpace space, XrSpace base, XrTime time) const {
        XrSpaceLocation l{XR_TYPE_SPACE_LOCATION};
        function<PFN_xrLocateSpace>("xrLocateSpace")(space, base, time, &l);
        return l;
    }
    Pose pose(XrSpace space, XrSpace base, XrTime time) const { return from_xr(where(space, base, time).pose); }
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

const std::string kOn = "[HeadSmoothing]\r\nEnabled=1\r\n";

// OFXR asks for the runtime's extensions before this layer has an instance (without an answer: no D3D12, no frame generation).
void before_the_instance(const fs::path& dll, const fs::path& work) {
    Flight f(dll, work, "before the instance", kOn);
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

// A second instance while the DLL is still loaded: what was below the first one may be gone.
void second_instance(const fs::path& dll, const fs::path& work) {
    Flight f(dll, work, "second instance", kOn);
    f.start();
    check(LoadLibraryW((f.folder / dll.filename()).c_str()) != nullptr, "held once more: each finish lets go of it once");
    f.finish();
    first_is_gone = true;
    PFN_xrVoidFunction function{};
    check(f.get(XR_NULL_HANDLE, "xrEnumerateInstanceExtensionProperties", &function) == XR_SUCCESS && function, "between two instances the runtime answers, not what was below the first");
    first_is_gone = false;
    f.start();
    f.fly(20);
    check(degrees(f.pose(f.view, f.local, f.now), runtime.head(f.now)) > 1e-3f, "the second one smooths too");
    f.finish();
}

void pass_through(const fs::path& dll, const fs::path& work) {
    for (const std::string& text : {std::string("[HeadSmoothing]\r\nEnabled=0\r\n"), std::string()}) {
        Flight f(dll, work, text.empty() ? "no ini" : "off", text);
        f.start();
        runtime.restless = false;
        bool same_views = true, same_spaces = true;
        runtime.locates = 0;
        for (int i = 0; i < 50; ++i) {
            f.now += kFrame;
            const Pose head = runtime.head(f.now);
            const auto views = f.views(f.stage, f.now);
            for (std::size_t eye = 0; eye < 2; ++eye) same_views = same_views && same(views[eye].pose, to_xr(inverse(kStage * Pose{}) * head * kEyes[eye]));
            same_spaces = same_spaces && same(f.where(f.view, f.local, f.now).pose, to_xr(inverse(Pose{}) * (head * Pose{})));
        }
        check(same_views && same_spaces, "every answer is the runtime's, bit for bit");
        check(runtime.locates == 100, "and the runtime is asked nothing more", runtime.locates);
        f.finish();
    }
}

void one_head(const fs::path& dll, const fs::path& work) {
    Flight f(dll, work, "one head", kOn);
    f.start();
    double raw = 0, filtered = 0;
    bool repeated = true, eyes = true, offset = true, stage = true, untouched = true, gaze = true, hand = true, together = true, out_of_order = true;
    const Pose ahead = turned(30, {0, 0, -0.1f});
    for (int i = 0; i < 400; ++i) {
        const XrTime t = f.now += 2 * kFrame;
        const auto views = f.views(f.local, t);
        const Pose head = f.pose(f.view, f.local, t);
        // Frame generation: the generated images after this one, and the present, before it.
        const auto later = f.views(f.local, t + 3 * kFrame);
        f.views(f.local, t + kFrame);
        f.where(f.view, f.local, t - kFrame / 2);
        out_of_order = out_of_order && same(f.views(f.local, t + 3 * kFrame)[0].pose, later[0].pose);

        const auto again = f.views(f.local, t);
        repeated = repeated && same(views[0].pose, again[0].pose) && same(views[1].pose, again[1].pose);
        const auto in_stage = f.views(f.stage, t);
        for (std::size_t eye = 0; eye < 2; ++eye) {
            eyes = eyes && close(from_xr(views[eye].pose), head * kEyes[eye]) && views[eye].fov.angleLeft == -0.9f;
            stage = stage && close(from_xr(in_stage[eye].pose), inverse(kStage) * head * kEyes[eye]);
            untouched = untouched && close(from_xr(f.views(f.view, t)[eye].pose), kEyes[eye]);
        }
        offset = offset && close(f.pose(f.view_ahead, f.local, t), head * ahead) && close(f.pose(f.view_ahead, f.view, t), ahead);
        gaze = gaze && close(f.pose(f.gaze, f.view, t), kGaze) && close(f.pose(f.view, f.gaze, t), inverse(kGaze)) && close(f.pose(f.gaze, f.local, t), head * kGaze);
        hand = hand && close(f.pose(f.hand, f.view_ahead, t), inverse(head * ahead) * kHand) && close(f.pose(f.hand, f.local, t), kHand);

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
        for (std::size_t k = 0; k < 3; ++k) together = together && close(from_xr(data[k].pose), f.pose(asked[k], f.stage, t));

        if (i < 100) continue;
        const Pose still = turned(0.02);  // the middle of the runtime's restless answers
        raw += std::pow(degrees(runtime.head(t), turned(0)), 2);
        filtered += std::pow(degrees(head, still), 2);
    }
    check(std::sqrt(raw / filtered) > 2.5, "the head trembles at least 2.5 times less, restless answers and all", std::sqrt(raw / filtered));
    check(repeated, "a display time asked again gives the same views, bit for bit");
    check(out_of_order, "also after an earlier one was asked");
    check(eyes, "the views are the eyes of the VIEW space's head");
    check(stage, "in another base too");
    check(untouched, "the eyes in the head are the runtime's");
    check(offset, "a VIEW space with an offset follows");
    check(gaze, "the gaze relative to the head is the runtime's, and moves with the filtered head elsewhere");
    check(hand, "a hand is where it was, seen from the filtered head");
    check(together, "xrLocateSpaces answers as xrLocateSpace");
    f.finish();
}

// The bridge gives the eye gaze, which the runtime's own list does not have.
void eye_tracker_bridge(const fs::path& dll, const fs::path& work) {
    Flight f(dll, work, "eye-tracker bridge", kOn);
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

// What looks like the gaze, or is asked for relative to the head, but does not move with it.
void hands(const fs::path& dll, const fs::path& work) {
    Flight f(dll, work, "hands", kOn);
    f.start();
    f.fly(100);
    const auto suggest = [&](XrAction act, const char* profile) {
        const XrActionSuggestedBinding binding{act, 1};
        XrInteractionProfileSuggestedBinding suggested{XR_TYPE_INTERACTION_PROFILE_SUGGESTED_BINDING};
        rt_StringToPath(f.instance, profile, &suggested.interactionProfile);
        suggested.countSuggestedBindings = 1;
        suggested.suggestedBindings = &binding;
        f.function<PFN_xrSuggestInteractionProfileBindings>("xrSuggestInteractionProfileBindings")(f.instance, &suggested);
    };
    const auto space_of = [&](XrAction act, const char* user) {
        XrActionSpaceCreateInfo info{XR_TYPE_ACTION_SPACE_CREATE_INFO};
        info.action = act;
        if (user) rt_StringToPath(f.instance, user, &info.subactionPath);
        info.poseInActionSpace.orientation.w = 1;
        XrSpace space{};
        f.function<PFN_xrCreateActionSpace>("xrCreateActionSpace")(f.session, &info, &space);
        return space;
    };
    const auto create = [&](XrAction used_again) {
        XrActionCreateInfo info{XR_TYPE_ACTION_CREATE_INFO};
        f.function<PFN_xrCreateAction>("xrCreateAction")(handle<XrActionSet>(), &info, &used_again);
        return used_again;
    };
    const char* const eyes = "/interaction_profiles/ext/eye_gaze_interaction";
    const char* const controller = "/interaction_profiles/khr/simple_controller";
    const auto head = [&] { return f.pose(f.view, f.local, f.now); };

    const XrAction both = create(XR_NULL_HANDLE);
    suggest(both, eyes);
    suggest(both, controller);
    runtime.actions[both] = Kind::hand;
    const XrSpace left = space_of(both, "/user/hand/left"), any = space_of(both, nullptr);
    runtime.actions[both] = Kind::gaze;
    const XrSpace look = space_of(both, "/user/eyes_ext");
    check(close(f.pose(left, f.local, f.now), kHand) && close(f.pose(any, f.local, f.now), kHand), "a controller that shares its action with the gaze stays where it is");
    check(close(f.pose(look, f.local, f.now), head() * kGaze), "and the eyes' space of that action moves with the head");

    const XrAction old = create(XR_NULL_HANDLE);
    suggest(old, eyes);
    create(old);
    suggest(old, controller);
    runtime.actions[old] = Kind::hand;
    const XrSpace again = space_of(old, "/user/hand/left"), again_any = space_of(old, nullptr);
    check(close(f.pose(again, f.local, f.now), kHand) && close(f.pose(again_any, f.local, f.now), kHand), "a hand whose action has the handle of an old gaze action too");

    runtime.restless = false;
    const auto joints = f.function<PFN_xrLocateHandJointsEXT>("xrLocateHandJointsEXT");
    const auto joint = [&](XrSpace base) {
        std::array<XrHandJointLocationEXT, 2> two{};
        XrHandJointLocationsEXT out{XR_TYPE_HAND_JOINT_LOCATIONS_EXT};
        out.jointCount = 2;
        out.jointLocations = two.data();
        XrHandJointsLocateInfoEXT info{XR_TYPE_HAND_JOINTS_LOCATE_INFO_EXT};
        info.baseSpace = base;
        info.time = f.now;
        joints(XR_NULL_HANDLE, &info, &out);
        return from_xr(two[1].pose);
    };
    f.fly(2);
    check(degrees(head(), runtime.head(f.now)) > 5e-3f, "the filtered head is not the real one here");
    check(close(joint(f.view), inverse(head()) * kHand) && close(joint(f.view_ahead), inverse(f.pose(f.view_ahead, f.local, f.now)) * kHand), "the joints of a hand are seen from the filtered head");
    check(close(joint(f.local), kHand), "and in the room they are where they were");
    for (const XrSpace space : {left, any, look, again, again_any}) f.function<PFN_xrDestroySpace>("xrDestroySpace")(space);
    f.finish();
}

// What DCS submits goes down as it is: the filtered poses it drew with.
void end_frame(const fs::path& dll, const fs::path& work) {
    Flight f(dll, work, "end frame", kOn);
    f.start();
    f.fly(100);
    const auto views = f.views(f.local, f.now);
    std::array<XrCompositionLayerProjectionView, 2> drawn{};
    for (std::size_t eye = 0; eye < 2; ++eye) drawn[eye].pose = views[eye].pose;
    const auto before = drawn;
    XrCompositionLayerProjection projection{XR_TYPE_COMPOSITION_LAYER_PROJECTION};
    projection.space = f.local;
    projection.viewCount = 2;
    projection.views = drawn.data();
    const XrCompositionLayerBaseHeader* layers[] = {reinterpret_cast<const XrCompositionLayerBaseHeader*>(&projection)};
    XrFrameEndInfo info{XR_TYPE_FRAME_END_INFO};
    info.displayTime = f.now;
    info.layerCount = 1;
    info.layers = layers;
    const auto end = f.function<PFN_xrEndFrame>("xrEndFrame");
    end(f.session, &info);
    check(runtime.ended == &info && info.layers == layers && projection.views == drawn.data(), "the runtime gets the very frame DCS submitted");
    check(std::memcmp(drawn.data(), before.data(), sizeof before) == 0, "with the filtered poses in it");
    check(end == rt_EndFrame, "the layer is not even in between");
    f.finish();
}

void starts_over(const fs::path& dll, const fs::path& work) {
    Flight f(dll, work, "starts over", kOn);
    f.start();
    runtime.restless = false;
    runtime.head = [](XrTime) { return turned(0); };
    f.fly(50);
    const XrTime change = f.now + 3 * kFrame;
    runtime.head = [change](XrTime t) { return turned(t < change ? 0 : 5); };
    XrEventDataReferenceSpaceChangePending event{XR_TYPE_EVENT_DATA_REFERENCE_SPACE_CHANGE_PENDING};
    event.session = f.session;
    event.referenceSpaceType = XR_REFERENCE_SPACE_TYPE_LOCAL;
    event.changeTime = change;
    XrEventDataBuffer buffer{XR_TYPE_EVENT_DATA_BUFFER};
    std::memcpy(&buffer, &event, sizeof event);
    runtime.events.push_back(buffer);
    XrEventDataBuffer got{XR_TYPE_EVENT_DATA_BUFFER};
    check(f.function<PFN_xrPollEvent>("xrPollEvent")(f.instance, &got) == XR_SUCCESS && std::memcmp(&got, &event, sizeof event) == 0, "DCS gets the recentre event");
    f.fly(3);
    check(degrees(f.pose(f.view, f.local, f.now), turned(5)) < 2e-3f, "a recentre of 5 degrees is taken at once", degrees(f.pose(f.view, f.local, f.now), turned(5)));
    f.fly(50);
    runtime.head = [](XrTime) { return turned(10); };
    f.fly(1);
    check(degrees(f.pose(f.view, f.local, f.now), turned(10)) > 1, "without one the same step is smoothed");
    f.fly(200);
    runtime.tracked = false;
    f.now += kFrame;
    check(f.where(f.view, f.local, f.now).locationFlags == 0 && same(f.where(f.view, f.local, f.now).pose, to_xr(inverse(Pose{}) * (turned(10) * Pose{}))), "a lost head passes as the runtime gives it");
    runtime.tracked = true;
    runtime.head = [](XrTime) { return turned(15); };
    f.fly(1);
    check(degrees(f.pose(f.view, f.local, f.now), turned(15)) < 2e-3f, "and the next one is taken at once");
    f.finish();
}

void settings_in_flight(const fs::path& dll, const fs::path& work) {
    Flight f(dll, work, "settings in flight", "[HeadSmoothing]\r\nEnabled=0\r\n");
    f.start();
    runtime.restless = false;
    const auto smoothed = [&] {
        double most = 0;
        for (int i = 0; i < 60; ++i) { f.fly(1); most = (std::max<double>)(most, degrees(f.pose(f.view, f.local, f.now), runtime.head(f.now))); }
        return most > 0.05;
    };
    check(!smoothed(), "off at the start");
    Sleep(20);  // the file's write time moves on
    f.ini(kOn + "RotMinCutoff=-5\r\nRotBeta=fast\r\nPosBeta=99999\r\n");
    check(f.says("settings: Enabled=1 RotMinCutoff=0.05 RotBeta=2 PosEnabled=1 PosMinCutoff=0.5 PosBeta=200 DCutoff=1"), "switched on in flight, absurd values brought into range");
    check(f.says("RotMinCutoff=-5 is out of range: 0.05 used") && f.says("RotBeta=fast is not a number the layer can use: 2 used") && f.says("PosBeta=99999 is out of range: 200 used"), "and the log says which");
    check(smoothed(), "and it smooths");
    Sleep(20);
    f.ini("[HeadSmoothing]\r\nEnabled=0\r\n");
    bool off{};
    for (int i = 0; i < 2000 && !off; ++i, Sleep(5)) off = !smoothed();
    check(off, "switched off in flight");
    f.finish();
}

void key(const fs::path& dll, const fs::path& work) {
    Flight f(dll, work, "key", kOn, L"120:6");
    f.start();
    runtime.restless = false;
    check(fake_keys::Install(f.module), "the layer's keyboard is the test's");
    f.fly(100);
    const auto press = [&](std::initializer_list<int> keys) {
        fake_keys::Hold(keys);
        f.fly(3);
        fake_keys::Hold({});
        f.fly(1);
        Sleep(350);  // the layer takes a press every 300 ms at most
    };
    const auto real = [&] { f.fly(1); return same(f.where(f.view, f.local, f.now).pose, to_xr(inverse(Pose{}) * (runtime.head(f.now) * Pose{}))); };
    check(!real(), "on at the start");
    const XrTime drawn = f.now;
    const auto before = f.views(f.local, drawn);
    press({VK_LMENU, VK_LSHIFT, VK_F9});
    check(same(f.views(f.local, drawn)[0].pose, before[0].pose), "the frame in flight keeps its head");
    check(real() && f.says("key: smoothing OFF"), "Alt+Shift+F9 switches it off");
    press({VK_LCONTROL, VK_LSHIFT, VK_F9});
    check(real(), "another key does not");
    press({VK_LMENU, VK_LSHIFT, VK_F9});
    f.fly(20);
    check(!real() && f.says("key: smoothing ON"), "and the key again on");
    {  // A combination: the app's reader hands the press over, no key is held.
        wchar_t name[64];
        dcsvr_flight_keys::BlockName(GetCurrentProcessId(), name);
        HANDLE mapping = OpenFileMappingW(FILE_MAP_READ | FILE_MAP_WRITE, FALSE, name);
        auto* block = mapping ? static_cast<dcsvr_flight_keys::Block*>(MapViewOfFile(mapping, FILE_MAP_READ | FILE_MAP_WRITE, 0, 0, sizeof(dcsvr_flight_keys::Block))) : nullptr;
        constexpr auto smoothing = dcsvr_flight_keys::kSmoothing;
        check(block && block->listening[smoothing] == 1, "the layer listens to its action");
        if (block) {
            InterlockedExchange(&block->pressedAt[smoothing], static_cast<LONG>(GetTickCount()));
            InterlockedIncrement(&block->presses[smoothing]);
            f.fly(3);
            check(real() && block->taken[smoothing] == block->presses[smoothing], "a press handed over switches it off");
            check((block->state[smoothing] & 0xFFFF) == 0x0101, "and the block says so");
            UnmapViewOfFile(block);
        }
        if (mapping) CloseHandle(mapping);
    }
    f.finish();
    Flight none(dll, work, "no such key", kOn, L"banana");
    none.start();
    check(none.says("DCSVR_SMOOTH_HOTKEY=banana is no key"), "a key that is none is said in the log");
    none.finish();
}

// DCS's threads and the presenter's ask at once: one head per display time, whoever was first.
void threads(const fs::path& dll, const fs::path& work) {
    Flight f(dll, work, "threads", kOn);
    f.start();
    constexpr int kTimes = 2000, kThreads = 4;
    std::array<std::vector<XrPosef>, kThreads> got;
    std::atomic<int> turn{};
    std::vector<std::thread> all;
    for (std::size_t n = 0; n < kThreads; ++n)
        all.emplace_back([&, n] {
            const auto locate = f.function<PFN_xrLocateSpace>("xrLocateSpace");
            for (int i = 0; i < kTimes; ++i) {
                ++turn;
                while (turn.load() < kThreads * i + kThreads) std::this_thread::yield();  // all at the same time, each time
                XrSpaceLocation l{XR_TYPE_SPACE_LOCATION};
                locate(f.view, f.local, f.now + (i + 1) * kFrame, &l);
                got[n].push_back(l.pose);
            }
        });
    for (auto& t : all) t.join();
    bool equal = true;
    for (std::size_t n = 1; n < kThreads; ++n)
        for (std::size_t i = 0; i < kTimes; ++i) equal = equal && same(got[0][i], got[n][i]);
    check(equal, "four threads get one head per display time");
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
    if (count < 3) { std::printf("head_smoothing_harness <layer dll> <work dir>\n"); return 1; }
    const fs::path dll = fs::absolute(arguments[1]), work = fs::absolute(arguments[2]);
    before_the_instance(dll, work);
    second_instance(dll, work);
    eye_tracker_bridge(dll, work);
    pass_through(dll, work);
    one_head(dll, work);
    hands(dll, work);
    end_frame(dll, work);
    starts_over(dll, work);
    settings_in_flight(dll, work);
    key(dll, work);
    threads(dll, work);
    std::printf(failures ? "%d failed\n" : "all passed\n", failures);
    return failures ? 1 : 0;
}
