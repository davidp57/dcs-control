using System.Globalization;
using System.Text;
using System.Text.RegularExpressions;
using DcsVr.Core;
using DcsVr.Core.Bindings;

namespace DcsVr.Tests;

/// <summary>Pivot and snap views in the app (docs/HEAD_VIEW.md): the settings, HeadView.ini, the layer's place in the chain,
/// its checks and keys, Live mode and Back to stock DCS. The layer itself has its own tests (native/head_view).</summary>
static class HeadViewTests
{
    const string View = HeadViewLayer.LayerName, Smoothing = HeadSmoothingLayer.LayerName, Quad = DeploymentPlanner.QuadViewsLayerName,
        Ofxr = "XR_APILAYER_XRFrameBridge_diagnostic", Pupil = "XR_APILAYER_DCSVR_pupil_shift", Bridge = "XR_APILAYER_MBUCCHIA_eye_trackers";

    static readonly SnapView[] Two = [new(1, "Left console", -65, -30, -5, 2.5, 10, .25), new(3, "Check six \"\u00c9\"", 150, 5, Hold: true)];
    static VrProfile Pivot(VrProfile p) => p with { Pivot = true };
    static VrProfile Snaps(VrProfile p) => p with { SnapViews = true, SnapViewList = Two };
    static Dictionary<string, string> Ini(VrProfile p) => IniFile.Parse(HeadViewLayer.Ini(p));
    static string Chain(ApplyPlan plan) => plan.LaunchEnvironment.GetValueOrDefault("XR_ENABLE_API_LAYERS") ?? "(unset)";
    static bool Ours(FileMutation f) => f.Path.Contains("headview", StringComparison.OrdinalIgnoreCase) || f.Path.Contains("head-view", StringComparison.OrdinalIgnoreCase);
    static bool Says(VrProfile p, string code, IssueSeverity severity) => ProfileValidation.Validate(p).Any(i => i.Code == code && i.Severity == severity);
    static bool Refused(VrProfile p, string code) => Says(p, code, IssueSeverity.Error);

    public static void Register()
    {
        Test("Head view: off in a new profile, in every preset and in an old one, and a profile with several snap views saves and reloads the same", () =>
        {
            foreach (var p in ProfilePresets.All.Append(new VrProfile()))
            {
                var text = JsonData.Serialize(p);
                Require(!p.Pivot && !p.SnapViews && !p.UsesHeadView && !text.Contains("pivot", StringComparison.OrdinalIgnoreCase) && !text.Contains("snapView", StringComparison.OrdinalIgnoreCase), p.Name);
            }
            var old = JsonData.Deserialize<VrProfile>(File.ReadAllText(Path.Combine(workspace, "tests/DcsVr.Tests/fixtures/profiles-0.7.4/presets/Daily.json")));
            Require(!old.UsesHeadView && old.SnapViewList.Count == 0 && old.PivotYawMultiplier == 1.5, "a real 0.7.4 preset");
            var changed = Snaps(Pivot(new())) with { PivotAtStart = true, PivotYawMultiplier = 2.1, PivotYawDeadzone = 12, PivotYawMaxExtra = 90, PivotPitchMultiplier = 1, PivotPitchDeadzone = 3, PivotPitchMaxExtra = 20,
                PivotRampSeconds = .5, PivotSmoothing = .4, PivotInSnapViews = true };
            var saved = JsonData.Serialize(changed); var read = JsonData.Deserialize<VrProfile>(saved);
            Require(read == changed && read.GetHashCode() == changed.GetHashCode() && read.SnapViewList.SequenceEqual(Two) && JsonData.Serialize(read) == saved, saved);
            Require(read != changed with { SnapViewList = [Two[0], Two[1] with { Yaw = 151 }] } && read != changed with { SnapViewList = [Two[0]] }, "another view is another profile");
            // By hand: a list that is null, or holds one.
            Require(JsonData.Deserialize<VrProfile>("""{"schemaVersion":2,"snapViewList":null}""").SnapViewList.Count == 0
                && JsonData.Deserialize<VrProfile>("""{"schemaVersion":2,"snapViewList":[null,{"slot":2}]}""").SnapViewList.Single() == new SnapView(2), "null");
        });
        Test("Head view: HeadView.ini has the layer's own defaults, a section for each snap view that is on, and plain numbers in every country", () =>
        {
            Require(string.Join(" ", Ini(Pivot(new())).Select(k => k.Key.Replace("Pivot.", "") + "=" + k.Value))
                == "Enabled=1 ActiveAtStart=0 YawMultiplier=1.5 YawDeadzone=8 YawMaxExtra=120 PitchMultiplier=1.5 PitchDeadzone=8 PitchMaxExtra=120 RampSeconds=0.35 Smoothing=0.2 ApplyToSnapViews=0", HeadViewLayer.Ini(Pivot(new())));
            var source = File.ReadAllText(Path.Combine(workspace, "native/head_view/settings.hpp"));
            foreach (var (key, value) in Ini(new() { SnapViews = true, SnapViewList = [new(1)] }).Where(k => !k.Key.EndsWith(".Name", StringComparison.Ordinal)))
            {
                var name = key[(key.IndexOf('.') + 1)..]; var m = Regex.Match(source, $@"(?:number|flag)\(""{name}"", ([\w.]+)");
                var fallback = m.Groups[1].Value switch { "false" => 0, "true" => 1, var text => double.Parse(text, CultureInfo.InvariantCulture) };
                Require(double.Parse(value, CultureInfo.InvariantCulture) == fallback, $"{key}={value}, the layer's own is {fallback}");
            }
            var both = Ini(Snaps(new()));
            Require(both["Pivot.Enabled"] == "0" && both["SnapView1.Name"] == "Left console" && both["SnapView1.Yaw"] == "-65" && both["SnapView1.Pitch"] == "-30" && both["SnapView1.RightCm"] == "-5" && both["SnapView1.UpCm"] == "2.5"
                && both["SnapView1.ForwardCm"] == "10" && both["SnapView1.TransitionSeconds"] == "0.25" && both["SnapView1.Hold"] == "0" && both["SnapView3.Yaw"] == "150" && both["SnapView3.Hold"] == "1", HeadViewLayer.Ini(Snaps(new())));
            // A section alone makes the view exist for the layer.
            Require(!HeadViewLayer.Ini(Snaps(new())).Contains("SnapView2", StringComparison.Ordinal) && !HeadViewLayer.Ini(Snaps(Pivot(new())) with { SnapViews = false }).Contains("[SnapView", StringComparison.Ordinal), "views that are not there");
            var culture = CultureInfo.CurrentCulture;
            try { CultureInfo.CurrentCulture = CultureInfo.GetCultureInfo("fr-FR"); Require(HeadViewLayer.Ini(Snaps(new())).Contains("UpCm=2.5", StringComparison.Ordinal) && HeadViewLayer.Ini(Snaps(new())).Contains("Yaw=-65", StringComparison.Ordinal), "invariant numbers"); }
            finally { CultureInfo.CurrentCulture = culture; }
        });
        Test("Head view: every value the checks accept is inside the range the layer keeps, and they refuse the others", () =>
        {
            var source = File.ReadAllText(Path.Combine(workspace, "native/head_view/settings.hpp"));
            static VrProfile One(SnapView view) => new() { SnapViews = true, SnapViewList = [view] };
            foreach (var (key, code, with) in new (string, string, Func<double, VrProfile>)[]
            {
                ("YawMultiplier", "pivot-yaw-multiplier", v => Pivot(new() { PivotYawMultiplier = v })), ("YawDeadzone", "pivot-yaw-deadzone", v => Pivot(new() { PivotYawDeadzone = v })), ("YawMaxExtra", "pivot-yaw-max", v => Pivot(new() { PivotYawMaxExtra = v })),
                ("PitchMultiplier", "pivot-pitch-multiplier", v => Pivot(new() { PivotPitchMultiplier = v })), ("PitchDeadzone", "pivot-pitch-deadzone", v => Pivot(new() { PivotPitchDeadzone = v })), ("PitchMaxExtra", "pivot-pitch-max", v => Pivot(new() { PivotPitchMaxExtra = v })),
                ("RampSeconds", "pivot-ramp", v => Pivot(new() { PivotRampSeconds = v })), ("Smoothing", "pivot-smoothing", v => Pivot(new() { PivotSmoothing = v })),
                ("Yaw", "snap-view-yaw", v => One(new(1, Yaw: v))), ("Pitch", "snap-view-pitch", v => One(new(1, Pitch: v))), ("RightCm", "snap-view-right", v => One(new(1, RightCm: v))), ("UpCm", "snap-view-up", v => One(new(1, UpCm: v))),
                ("ForwardCm", "snap-view-forward", v => One(new(1, ForwardCm: v))), ("TransitionSeconds", "snap-view-transition", v => One(new(1, TransitionSeconds: v))),
            })
            {
                var m = Regex.Match(source, $@"number\(""{key}"", [\d.]+, (-?[\d.]+), ([\d.]+)\)"); Require(m.Success, key + " is not read where this test looks");
                var lo = double.Parse(m.Groups[1].Value, CultureInfo.InvariantCulture); var hi = double.Parse(m.Groups[2].Value, CultureInfo.InvariantCulture);
                foreach (var v in new[] { lo, hi, (lo + hi) / 2 }) Require(!ProfileValidation.Validate(with(v)).Any(i => i.Code == code), $"{key} {v}");
                foreach (var v in new[] { lo - .01, hi + .01, double.NaN }) Require(Refused(with(v), code) && !Refused(with(v) with { Pivot = false, SnapViews = false }, code), $"{key} {v}: refused, and only while the feature is on");
            }
            Require(Refused(One(new(0)), "snap-view-slots") && Refused(One(new(17)), "snap-view-slots") && !Refused(One(new(16)), "snap-view-slots") && Refused(new() { SnapViews = true, SnapViewList = [new(2), new(2)] }, "snap-view-slots"), "numbers 1 to 16, once each");
            Require(Refused(One(new(1, new string('x', HeadViewLayer.LabelMax + 1))), "snap-view-name") && Refused(One(new(1, "a\n[Pivot]")), "snap-view-name") && Refused(One(new(1, null!)), "snap-view-name") && !Refused(One(new(1)), "snap-view-name"), "a name that fits in its line");
            Require(!ProfileValidation.Validate(Snaps(Pivot(new()))).Any(i => i.Code.StartsWith("pivot", StringComparison.Ordinal) || i.Code.StartsWith("snap", StringComparison.Ordinal)), "the defaults say nothing");
        });
        Test("Head view: refused with VectorXR's head rotation, a warning with Fast head-turn compensation, one about XRNeckSafer in Checks", () =>
        {
            foreach (var p in new[] { Pivot(new()), Snaps(new()) })
            {
                Require(Refused(p with { KeepVectorXrHeadRotation = true }, "head-view-vectorxr") && !Refused(p, "head-view-vectorxr"), "only one function may turn the head");
                var compensated = p with { QuadViews = QuadProvider.QuadViewsFoveated, FrameGen = FrameGeneration.Off, HeadTurnCompensation = true };
                Require(compensated.UsesHeadTurnCompensation && Says(compensated, "head-view-edges", IssueSeverity.Warning) && !Refused(compensated, "head-view-edges") && !Says(compensated with { HeadTurnCompensation = false }, "head-view-edges", IssueSeverity.Warning), "never flown together");
                var neck = new InventorySnapshot { Layers = [new("CurrentUser", "neck.json", true, "XR_APILAYER_NOVENDOR_XRNeckSafer", "neck.dll", true)] };
                Require(HeadViewLayer.Checks(p, neck).Single().State == CheckState.Warning && !HeadViewLayer.Checks(p, new()).Any() && !HeadViewLayer.Checks(new(), neck).Any(), "XRNeckSafer");
            }
            Require(!Refused(new() { KeepVectorXrHeadRotation = true }, "head-view-vectorxr") && !Refused(new() { KeepVectorXrHeadRotation = true, SnapViews = true }, "head-view-vectorxr"), "off, or on without a view");
        });
        Test("Head view in the chain: Quad Views, head view, OFXR, head smoothing, the eye-tracker bridge; off or on a monitor nothing of it is planned", () =>
        {
            var exe = Make("view-chain/game/bin/DCS.exe", "fixture"); var options = Make("view-chain/sg/DCS/Config/options.lua", Lua);
            var runtime = Make("view-chain/runtime.json", "{\"runtime\":{\"library_path\":\"runtime.dll\"}}"); Make("view-chain/runtime.dll", "fixture");
            string Dll(string folder, string name) => Make("view-chain/components/" + folder + "/" + name, "fixture");
            var quad = Path.GetDirectoryName(Dll("quadviews", Quad + ".dll"))!;
            Make("view-chain/components/quadviews/settings.cfg", "[exe:DCS]\n");
            Make("view-chain/components/quadviews/openxr-api-layer.json", $$"""{"file_format_version":"1.0.0","api_layer":{"name":"{{Quad}}","library_path":".\\{{Quad}}.dll","api_version":"1.0","implementation_version":"1","description":"fixture","disable_environment":"DISABLE_QUAD"} }""");
            var eyes = Make("view-chain/gaze/eye.json", $$"""{"file_format_version":"1.0.0","api_layer":{"name":"{{Bridge}}","library_path":"eye.dll","api_version":"1.0","implementation_version":"1","description":"fixture","disable_environment":"DISABLE_EYES"} }""");
            var all = new ComponentLocations(null, null, null, quad, Dll("ofxr", Ofxr + ".dll"), PupilShiftDll: Dll("pupilshift", Pupil + ".dll"),
                HeadSmoothingDll: Dll("headsmoothing", HeadSmoothingLayer.DllName), HeadViewDll: Dll("headview", HeadViewLayer.DllName));
            var plain = new InventorySnapshot { DcsExecutable = exe, OptionsPath = options, PimaxRuntime = runtime, SteamVrRuntime = runtime };
            var bridged = plain with { Layers = [new("CurrentUser", eyes, true, Bridge, Make("view-chain/gaze/eye.dll", "fixture"), true)] };
            ApplyPlan Build(VrProfile p, InventorySnapshot? inventory = null, ComponentLocations? parts = null) => new DeploymentPlanner(parts ?? all).Build(p, inventory ?? plain, Path.Combine(root, "view-chain/managed"));
            var tracked = new VrProfile { QuadViews = QuadProvider.QuadViewsFoveated, Gaze = GazeMode.EyeTracked };
            foreach (var (what, p, inventory, chain) in new (string, VrProfile, InventorySnapshot, string)[]
            {
                ("nothing else", new() { QuadViews = QuadProvider.None }, plain, View),
                ("Quad Views", new() { QuadViews = QuadProvider.QuadViewsFoveated }, plain, Quad + ";" + View),
                ("head smoothing", new() { QuadViews = QuadProvider.None, HeadSmoothing = true }, plain, View + ";" + Smoothing),
                ("all three", new() { QuadViews = QuadProvider.QuadViewsFoveated, FrameGen = FrameGeneration.Nvidia, HeadSmoothing = true }, plain, string.Join(';', Quad, View, Ofxr, Smoothing)),
                ("with Pupil shift", tracked with { FrameGen = FrameGeneration.Nvidia, PupilShift = true, HeadSmoothing = true }, plain, string.Join(';', Pupil, Quad, View, Ofxr, Smoothing)),
                ("with the bridge", tracked with { Runtime = RuntimeKind.SboysSteamVr, FrameGen = FrameGeneration.Nvidia, HeadSmoothing = true }, bridged, string.Join(';', Quad, View, Ofxr, Smoothing, Bridge)),
                ("the bridge alone", tracked with { Runtime = RuntimeKind.SboysSteamVr }, bridged, string.Join(';', Quad, View, Bridge)),
            })
                foreach (var with in new Func<VrProfile, VrProfile>[] { Pivot, Snaps })
                {
                    var on = Build(with(p), inventory); Require(Chain(on) == chain, what + ": " + Chain(on));
                    Require(DeploymentPlanner.LoadsOwnLayers(with(p).ForLaunch(), inventory, true), what + ": the cheap check says so too");
                    // Off: the same plan as an app that has no such layer, byte for byte.
                    var off = Build(p, inventory); var without = Build(p, inventory, all with { HeadViewDll = null });
                    Require(!off.Files.Any(Ours) && !off.LaunchEnvironment.Any(e => (e.Key + e.Value).Contains("head_view", StringComparison.OrdinalIgnoreCase)), what + ": off");
                    Require(off.Files.Select(f => (f.Path, f.Source.Sha256)).SequenceEqual(without.Files.Select(f => (f.Path, f.Source.Sha256))) && off.LaunchEnvironment.OrderBy(e => e.Key, StringComparer.Ordinal).SequenceEqual(without.LaunchEnvironment.OrderBy(e => e.Key, StringComparer.Ordinal)), what + ": off, the same plan");
                    // On, it only adds: the lists that name the layer change, and options.lua where it is the only layer.
                    string[] lists = ["profile.json", "launch.json", .. DeploymentPlanner.LoadsOwnLayers(p.ForLaunch(), inventory, true) ? Array.Empty<string>() : ["options.lua"]];
                    var others = on.Files.Where(f => !Ours(f) && !lists.Contains(Path.GetFileName(f.Path))).Select(f => (f.Path, f.Source.Sha256)).ToArray();
                    var before = off.Files.Where(f => !lists.Contains(Path.GetFileName(f.Path))).Select(f => (f.Path, f.Source.Sha256)).ToArray();
                    Require(others.SequenceEqual(before), what + ": on, the other files: " + string.Join(", ", others.Except(before).Concat(before.Except(others)).Select(f => f.Path).Distinct()));
                }
            var files = Build(Snaps(tracked)).Files.Where(Ours).ToDictionary(f => Path.GetFileName(f.Path));
            Require(files.Keys.Order(StringComparer.Ordinal).SequenceEqual(["HeadView.ini", HeadViewLayer.DllName, "head-view.json"]), string.Join(", ", files.Keys));
            Require(Path.GetDirectoryName(files["HeadView.ini"].Path) == Path.GetDirectoryName(files[HeadViewLayer.DllName].Path), "the layer reads the ini beside its DLL");
            Require(Encoding.UTF8.GetString(files["HeadView.ini"].Content) == HeadViewLayer.Ini(Snaps(tracked)), "no byte order mark, no UTF-16");
            var manifest = Encoding.UTF8.GetString(files["head-view.json"].Content); Require(manifest.Contains($"\"{View}\"") && manifest.Contains(HeadViewLayer.DllName), manifest);
            foreach (var idle in new[] { Snaps(Pivot(tracked)) with { Desktop = true }, tracked with { SnapViews = true }, Snaps(tracked) with { SnapViews = false } })
                Require(!Build(idle).Files.Any(Ours) && !Chain(Build(idle)).Contains(View), "a monitor, no view yet, views kept but off");
            Throws<InvalidDataException>(() => Build(Pivot(tracked), null, all with { HeadViewDll = null }));
            // Loaded by Launch DCS alone, so a DCS started without it has to say so.
            string Missed(VrProfile p) => string.Join(", ", LaunchNotice.Parts(p).Select(part => part.Name).Where(n => n is "Pivot" or "Snap views"));
            Require(Missed(Snaps(Pivot(tracked))) == "Pivot, Snap views" && Missed(Pivot(tracked)) == "Pivot" && Missed(tracked) == "" && Missed(Pivot(tracked) with { Desktop = true }) == "", "DCS started without Launch DCS");
        });
        Test("Head view keys: only those the applied profile uses", () =>
        {
            BindingInput[] key = [BindingInput.OfKey(0x70)];
            var file = BindingsFile.Empty.WithHeadView("headPivot", key).WithHeadView("headSetOrigin", key).WithHeadView("headSnapView1", key).WithHeadView("headSnapView2", key).WithHeadView("headSnapView3", key);
            string Active(VrProfile p) => string.Join(" ", HeadViewLayer.ActiveKeys(file, p).Select(b => b.Action));
            Require(Active(Snaps(new())) == "headPivot headSetOrigin headSnapView1 headSnapView3", Active(Snaps(new())));
            Require(Active(Snaps(Pivot(new())) with { SnapViews = false }) == "headPivot headSetOrigin" && Active(new()) == "" && Active(Snaps(Pivot(new())) with { Desktop = true }) == "", "pivot alone, nothing, a monitor");
        });
        Test("Head view: the shipped layer is checked before it is planned, its values change while DCS runs, and Back to stock DCS leaves nothing of it", () =>
        {
            var f = E2e("view-live"); var inventory = E2eInventory(f); var before = E2eTree(f, "game", "sg");
            var draft = ProfileValidation.ResolveFeatures(Snaps(Pivot(new() { Id = "view", Name = "View", QuadViews = QuadProvider.QuadViewsFoveated, RefreshFromHeadset = false, FoveaSource = FoveaSource.Profile })));
            Require(f.Service.SyncApplied(draft, inventory) is { Kind: LaunchSyncKind.Applied } && f.Service.SyncApplied(draft, inventory).Kind == LaunchSyncKind.Unchanged, "applied once");
            var ini = LiveEntry(f, HeadViewLayer.IniName).Path; var folder = Path.GetDirectoryName(ini)!;
            LiveApplyResult Live(VrProfile p) => WhileDcsRuns(f, () => f.Service.ApplyLive(p, inventory));
            var applied = f.Service.ReadAppliedProfile()!; var tagged = LiveSettings.AvailableFields(applied.Profile, applied.Journal, inventory.DcsSettings);
            Require(new[] { "pivot", "pivotYawMultiplier", "pivotInSnapViews", "snapViews", "snapViewList" }.All(tagged.Contains), string.Join(", ", tagged));
            var changed = draft with { PivotYawMultiplier = 2, SnapViewList = [Two[0] with { Yaw = -70 }, new(5, "New")] };
            var live = Live(changed);
            Require(live.Waiting.Count == 0 && live.Applied.Count == 2 && live.Written.Select(Path.GetFileName).SequenceEqual([HeadViewLayer.IniName]) && File.ReadAllText(ini) == HeadViewLayer.Ini(changed), live.Message);
            var snapsOnly = changed with { Pivot = false };
            live = Live(snapsOnly); Require(live.Waiting.Count == 0 && File.ReadAllText(ini) == HeadViewLayer.Ini(snapsOnly), "one of the two off: " + live.Message);
            // The program that reads the keys goes by what is in flight: a view that came since the launch has its key at once.
            Require(f.Service.InFlight(f.Service.ReadAppliedProfile()!) is { Pivot: false } now && now.SnapViewList.SequenceEqual(snapsOnly.SnapViewList), "in flight");
            // The last one off takes the layer out, which only a new start of DCS can.
            live = Live(snapsOnly with { SnapViews = false }); Require(live.Waiting.SequenceEqual(["snapViews"]) && live.Written.Count == 0 && File.ReadAllText(ini) == HeadViewLayer.Ini(snapsOnly), "both off: " + live.Message);
            // The switches' tags say what one change alone does: Pivot off waits without a view to keep the layer, and without a
            // view the other switch does nothing. The first view added in flight is there at once all the same.
            string[] Switches() { var now = f.Service.ReadAppliedProfile()!; return [.. LiveSettings.AvailableFields(now.Profile, now.Journal, inventory.DcsSettings).Where(n => n is "pivot" or "snapViews")]; }
            f.Service.SyncApplied(draft with { SnapViews = false }, inventory); Require(Switches().SequenceEqual(["snapViews"]), "Pivot with views kept: " + string.Join(", ", Switches()));
            f.Service.SyncApplied(draft with { Pivot = false }, inventory); Require(Switches().SequenceEqual(["pivot"]), "views alone: " + string.Join(", ", Switches()));
            var none = draft with { SnapViews = false, SnapViewList = [] };
            f.Service.SyncApplied(none, inventory); Require(Switches().Length == 0, "Pivot without a view: " + string.Join(", ", Switches()));
            live = Live(none with { SnapViews = true, SnapViewList = [new(1, Yaw: 30)] });
            Require(live.Waiting.Count == 0 && live.Applied.Order(StringComparer.Ordinal).SequenceEqual(["snapViewList", "snapViews"]) && File.ReadAllText(ini).Contains("[SnapView1]", StringComparison.Ordinal), "the first view in flight: " + live.Message);
            f.Service.SyncApplied(draft, inventory);
            // The logs the layer writes go with it, also the one of a second DCS start.
            foreach (var log in new[] { "HeadView.log", "HeadView.4321.log" }) File.WriteAllText(Path.Combine(folder, log), "written by the layer");
            Require(f.Service.RestoreOriginals().Complete && !Directory.Exists(folder), "Back to stock DCS left " + folder);
            Require(E2eTree(f, "game", "sg").SequenceEqual(before), "DCS's folders are as they were"); E2eCheckClean(f, "Back to stock DCS");
            // Applied again, then launched without it: gone too. VectorXR's rotation beside it is refused before anything is written.
            f.Service.SyncApplied(draft, inventory); f.Service.SyncApplied(draft with { Pivot = false, SnapViews = false }, inventory);
            Require(!File.Exists(ini) && !Directory.Exists(folder), "the next launch without it takes it out");
            Throws<InvalidDataException>(() => f.Service.Preview(draft with { KeepVectorXrHeadRotation = true }, inventory));
            File.AppendAllText(Path.Combine(f.Service.DistributionRoot, "components", HeadViewLayer.FolderName, HeadViewLayer.DllName), "changed");
            Throws<InvalidDataException>(() => f.Service.Preview(draft, inventory));
            f.Service.Preview(draft with { Pivot = false, SnapViews = false }, inventory);
        });
    }
}
