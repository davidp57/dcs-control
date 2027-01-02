using System.Globalization;
using System.Text;
using System.Text.RegularExpressions;
using DcsVr.Core;

namespace DcsVr.Tests;

/// <summary>Head smoothing in the app (docs/HEAD_SMOOTHING.md): the settings, HeadSmoothing.ini, the layer's place in the
/// chain, Live mode and Back to stock DCS. The layer itself has its own tests (native/head_smoothing).</summary>
static class HeadSmoothingTests
{
    const string Smoothing = HeadSmoothingLayer.LayerName, Quad = DeploymentPlanner.QuadViewsLayerName, Ofxr = "XR_APILAYER_XRFrameBridge_diagnostic",
        Pupil = "XR_APILAYER_DCSVR_pupil_shift", Bridge = "XR_APILAYER_MBUCCHIA_eye_trackers";

    static VrProfile On(VrProfile p) => p with { HeadSmoothing = true };
    static Dictionary<string, string> Ini(VrProfile p) => IniFile.Parse(HeadSmoothingLayer.Ini(p));
    static string Chain(ApplyPlan plan) => plan.LaunchEnvironment.GetValueOrDefault("XR_ENABLE_API_LAYERS") ?? "(unset)";
    static bool Ours(FileMutation f) => f.Path.Contains("smoothing", StringComparison.OrdinalIgnoreCase);
    static bool Refused(VrProfile p, string code) => ProfileValidation.Validate(p).Any(i => i.Code == code && i.Severity == IssueSeverity.Error);

    public static void Register()
    {
        Test("Head smoothing: off in a new profile, in every preset and in an old one, and none of its settings is in a file while they are unchanged", () =>
        {
            foreach (var p in ProfilePresets.All.Append(new VrProfile()))
                Require(!p.HeadSmoothing && !JsonData.Serialize(p).Contains("smoothing", StringComparison.OrdinalIgnoreCase), p.Name);
            var old = JsonData.Deserialize<VrProfile>(File.ReadAllText(Path.Combine(workspace, "tests/DcsVr.Tests/fixtures/profiles-0.7.4/presets/Daily.json")));
            Require(!old.HeadSmoothing && old.HeadSmoothingStrength == 100 && old.HeadSmoothingToggleKey == HeadSmoothingLayer.DefaultKey && !JsonData.Serialize(old).Contains("smoothing", StringComparison.OrdinalIgnoreCase), "a real 0.7.4 preset");
            var changed = On(new VrProfile()) with { HeadSmoothingStrength = 150, HeadSmoothingRotationCutoff = .8, HeadSmoothingRotationBeta = 3.5, HeadSmoothingPosition = false,
                HeadSmoothingPositionCutoff = .7, HeadSmoothingPositionBeta = 12, HeadSmoothingSpeedCutoff = 2, HeadSmoothingToggleKey = "Off" };
            Require(JsonData.Deserialize<VrProfile>(JsonData.Serialize(changed)) == changed, "saved and read back");
        });
        Test("Head smoothing: HeadSmoothing.ini has the layer's own defaults at strength 100, and the strength moves the two cutoffs alone", () =>
        {
            var header = File.ReadAllText(Path.Combine(workspace, "native/head_smoothing/one_euro.hpp"));
            var normal = Ini(On(new()));
            Require(string.Join(" ", normal.Select(k => k.Key.Replace("HeadSmoothing.", "") + "=" + k.Value)) == "Enabled=1 RotMinCutoff=1 RotBeta=2 PosEnabled=1 PosMinCutoff=0.5 PosBeta=20 DCutoff=1", HeadSmoothingLayer.Ini(On(new())));
            Require(Regex.IsMatch(header, @"rotation\{1\.0f, 2\.0f\}") && Regex.IsMatch(header, @"position\{0\.5f, 20\.0f\}"), "the layer's defaults are no longer these: change VrProfile's with them");
            var strong = Ini(On(new() { HeadSmoothingStrength = 200 })); var light = Ini(On(new() { HeadSmoothingStrength = 50 }));
            Require(strong["HeadSmoothing.RotMinCutoff"] == "0.5" && strong["HeadSmoothing.PosMinCutoff"] == "0.25" && light["HeadSmoothing.RotMinCutoff"] == "2" && light["HeadSmoothing.PosMinCutoff"] == "1", "cutoffs");
            foreach (var key in normal.Keys.Where(k => !k.Contains("MinCutoff"))) Require(strong[key] == normal[key] && light[key] == normal[key], key);
            Require(Ini(On(new() { HeadSmoothingPosition = false }))["HeadSmoothing.PosEnabled"] == "0" && Ini(new())["HeadSmoothing.Enabled"] == "0" && Ini(On(new() { Desktop = true }))["HeadSmoothing.Enabled"] == "0", "switches");
            Require(HeadSmoothingLayer.Ini(On(new())).All(c => c < 128), "the layer reads plain ASCII or UTF-8");
            // A decimal comma would be no number to the layer.
            var culture = CultureInfo.CurrentCulture;
            try { CultureInfo.CurrentCulture = CultureInfo.GetCultureInfo("fr-FR"); Require(Ini(On(new()))["HeadSmoothing.PosMinCutoff"] == "0.5", "invariant numbers"); }
            finally { CultureInfo.CurrentCulture = culture; }
        });
        Test("Head smoothing: every value the checks accept is inside the range the layer keeps, and they refuse the others", () =>
        {
            var source = File.ReadAllText(Path.Combine(workspace, "native/head_smoothing/settings.hpp"));
            (double Lo, double Hi) Range(string key)
            {
                var m = Regex.Match(source, $@"number\(""{key}"", [^,]+, ([\d.]+)f, ([\d.]+)f\)"); Require(m.Success, key + " is not read where this test looks");
                return (double.Parse(m.Groups[1].Value, CultureInfo.InvariantCulture), double.Parse(m.Groups[2].Value, CultureInfo.InvariantCulture));
            }
            foreach (var (key, code, with) in new (string, string, Func<double, VrProfile>)[]
            {
                ("RotMinCutoff", "smoothing-rotation-cutoff", v => new() { HeadSmoothingRotationCutoff = v }), ("RotBeta", "smoothing-rotation-beta", v => new() { HeadSmoothingRotationBeta = v }),
                ("PosMinCutoff", "smoothing-position-cutoff", v => new() { HeadSmoothingPositionCutoff = v }), ("PosBeta", "smoothing-position-beta", v => new() { HeadSmoothingPositionBeta = v }),
                ("DCutoff", "smoothing-speed-cutoff", v => new() { HeadSmoothingSpeedCutoff = v }),
            })
            {
                var (lo, hi) = Range(key);
                foreach (var v in new[] { lo, hi, (lo + hi) / 2 })
                    foreach (var strength in new[] { HeadSmoothingLayer.StrengthMin, 100, HeadSmoothingLayer.StrengthMax })
                    {
                        var p = On(with(v)) with { HeadSmoothingStrength = strength };
                        var written = double.Parse(Ini(p)["HeadSmoothing." + key], CultureInfo.InvariantCulture);
                        Require(!Refused(p, code) && written >= lo && written <= hi, $"{key} {v} at {strength}: {written}");
                    }
                foreach (var v in new[] { lo - .01, hi + .01, double.NaN }) Require(Refused(On(with(v)), code) && !Refused(with(v), code), $"{key} {v}: refused, and only while the feature is on");
            }
            Require(Refused(On(new() { HeadSmoothingStrength = 24 }), "smoothing-strength") && Refused(On(new() { HeadSmoothingStrength = 301 }), "smoothing-strength"), "strength");
            Require(!ProfileValidation.Validate(On(new())).Any(i => i.Code.StartsWith("smoothing", StringComparison.Ordinal)), "the defaults say nothing");
        });
        Test("Head smoothing: a key of its own, free in DCS, checked as the other in-flight keys and only while the feature is on", () =>
        {
            var every = On(new() { QuadViews = QuadProvider.QuadViewsFoveated, Gaze = GazeMode.EyeTracked, FrameGen = FrameGeneration.Nvidia, EngineOptimizations = true, NeuralRendering = true,
                PupilShift = true, DepthBoost = true, FarDepth = true, BinauralAudio = true });
            Require(!ProfileValidation.Validate(every).Any(i => i.Code.StartsWith("hotkey-conflict", StringComparison.Ordinal) || i.Code.StartsWith("smoothing", StringComparison.Ordinal)), "the default beside every other default");
            foreach (var key in new[] { NeuralHotkeys.Default, NeuralHotkeys.DiagnosticDefault, NeuralHotkeys.EngineDefault, NeuralHotkeys.PupilDefault, NeuralHotkeys.DepthBoostDefault, NeuralHotkeys.FarDepthDefault, NeuralHotkeys.AudioDefault })
                Require(Refused(every with { HeadSmoothingToggleKey = key }, "hotkey-conflict") && !Refused(every with { HeadSmoothing = false, HeadSmoothingToggleKey = key }, "hotkey-conflict"), key);
            Require(Refused(every with { HeadSmoothingToggleKey = "120:3" }, "smoothing-hotkey") && Refused(every with { HeadSmoothingToggleKey = "nonsense" }, "smoothing-hotkey")
                && Refused(every with { HeadSmoothingToggleKey = "joy:044F:0402:3" }, "smoothing-hotkey"), "the engine's own keys, no key at all, a joystick button");
            Require(ProfileValidation.Validate(every with { HeadSmoothingToggleKey = "120:7" }).Any(i => i.Code == "hotkey-conflict") == false
                && ProfileValidation.Validate(every with { HeadSmoothingToggleKey = "121:7" }).Any(i => i.Code == "hotkey-conflict" && i.Severity == IssueSeverity.Warning), "AltGr works it with Depth boost's key");
        });
        Test("Head smoothing in the chain: below every other layer, with and without Quad Views and frame generation, above the eye-tracker bridge; off or on a monitor nothing of it is planned", () =>
        {
            var exe = Make("head-chain/game/bin/DCS.exe", "fixture"); var options = Make("head-chain/sg/DCS/Config/options.lua", Lua);
            var runtime = Make("head-chain/runtime.json", "{\"runtime\":{\"library_path\":\"runtime.dll\"}}"); Make("head-chain/runtime.dll", "fixture");
            var dll = Make("head-chain/components/headsmoothing/" + HeadSmoothingLayer.DllName, "layer");
            var quad = Path.GetDirectoryName(Make("head-chain/components/quadviews/" + Quad + ".dll", "fixture"))!;
            Make("head-chain/components/quadviews/settings.cfg", "[exe:DCS]\n");
            Make("head-chain/components/quadviews/openxr-api-layer.json", $$"""{"file_format_version":"1.0.0","api_layer":{"name":"{{Quad}}","library_path":".\\{{Quad}}.dll","api_version":"1.0","implementation_version":"1","description":"fixture","disable_environment":"DISABLE_QUAD"} }""");
            var eyes = Make("head-chain/gaze/eye.json", $$"""{"file_format_version":"1.0.0","api_layer":{"name":"{{Bridge}}","library_path":"eye.dll","api_version":"1.0","implementation_version":"1","description":"fixture","disable_environment":"DISABLE_EYES"} }""");
            var all = new ComponentLocations(null, null, null, quad, Make("head-chain/components/ofxr/" + Ofxr + ".dll", "fixture"), PupilShiftDll: Make("head-chain/components/pupilshift/" + Pupil + ".dll", "fixture"), HeadSmoothingDll: dll);
            var plain = new InventorySnapshot { DcsExecutable = exe, OptionsPath = options, PimaxRuntime = runtime, SteamVrRuntime = runtime };
            var bridged = plain with { Layers = [new("CurrentUser", eyes, true, Bridge, Make("head-chain/gaze/eye.dll", "fixture"), true)] };
            ApplyPlan Build(VrProfile p, InventorySnapshot? inventory = null, ComponentLocations? parts = null) => new DeploymentPlanner(parts ?? all).Build(p, inventory ?? plain, Path.Combine(root, "head-chain/managed"));
            var tracked = new VrProfile { QuadViews = QuadProvider.QuadViewsFoveated, Gaze = GazeMode.EyeTracked };
            foreach (var (what, p, inventory, chain) in new (string, VrProfile, InventorySnapshot, string)[]
            {
                ("nothing else", new() { QuadViews = QuadProvider.None }, plain, Smoothing),
                ("Quad Views", new() { QuadViews = QuadProvider.QuadViewsFoveated }, plain, Quad + ";" + Smoothing),
                ("frame generation", new() { QuadViews = QuadProvider.None, FrameGen = FrameGeneration.Nvidia }, plain, Ofxr + ";" + Smoothing),
                ("both", new() { QuadViews = QuadProvider.QuadViewsFoveated, FrameGen = FrameGeneration.Nvidia }, plain, Quad + ";" + Ofxr + ";" + Smoothing),
                ("both, with Pupil shift", tracked with { FrameGen = FrameGeneration.Nvidia, PupilShift = true }, plain, string.Join(';', Pupil, Quad, Ofxr, Smoothing)),
                ("the bridge, no frame generation", tracked with { Runtime = RuntimeKind.SboysSteamVr }, bridged, string.Join(';', Quad, Smoothing, Bridge)),
                ("the bridge and frame generation", tracked with { Runtime = RuntimeKind.SboysSteamVr, FrameGen = FrameGeneration.Nvidia }, bridged, string.Join(';', Quad, Ofxr, Smoothing, Bridge)),
            })
            {
                var on = Build(On(p), inventory); Require(Chain(on) == chain, what + ": " + Chain(on));
                Require(DeploymentPlanner.LoadsOwnLayers(On(p).ForLaunch(), inventory, true), what + ": the cheap check says so too");
                Require(on.LaunchEnvironment[HeadSmoothingLayer.HotkeyVariable] == "120:6", what + ": its key");
                // Off: the same plan as an app that has no such layer, byte for byte.
                var off = Build(p, inventory); var without = Build(p, inventory, all with { HeadSmoothingDll = null });
                Require(!off.Files.Any(Ours) && !off.LaunchEnvironment.Any(e => (e.Key + e.Value).Contains("smooth", StringComparison.OrdinalIgnoreCase)), what + ": off");
                Require(off.Files.Select(f => (f.Path, f.Source.Sha256)).SequenceEqual(without.Files.Select(f => (f.Path, f.Source.Sha256))), what + ": off, the files");
                // On, it only adds: everything else stays as it is, but for the lists that name the layer.
                // options.lua too where it is the only layer: DCS's own Quad Views goes off with any layer of ours.
                string[] lists = ["profile.json", "launch.json", .. DeploymentPlanner.LoadsOwnLayers(p.ForLaunch(), inventory, true) ? Array.Empty<string>() : ["options.lua"]];
                var others = on.Files.Where(f => !Ours(f) && !lists.Contains(Path.GetFileName(f.Path))).Select(f => (f.Path, f.Source.Sha256)).ToArray();
                var before = off.Files.Where(f => !lists.Contains(Path.GetFileName(f.Path))).Select(f => (f.Path, f.Source.Sha256)).ToArray();
                Require(others.SequenceEqual(before), what + ": on, the other files: " + string.Join(", ", others.Except(before).Concat(before.Except(others)).Select(f => f.Path).Distinct()));
            }
            var files = Build(On(tracked)).Files.Where(Ours).ToDictionary(f => Path.GetFileName(f.Path));
            Require(files.Keys.Order(StringComparer.Ordinal).SequenceEqual(["HeadSmoothing.ini", HeadSmoothingLayer.DllName, "head-smoothing.json"]), string.Join(", ", files.Keys));
            Require(Path.GetDirectoryName(files["HeadSmoothing.ini"].Path) == Path.GetDirectoryName(files[HeadSmoothingLayer.DllName].Path), "the layer reads the ini beside its DLL");
            Require(Encoding.UTF8.GetString(files["HeadSmoothing.ini"].Content) == HeadSmoothingLayer.Ini(On(tracked)), "no byte order mark, no UTF-16");
            var manifest = Encoding.UTF8.GetString(files["head-smoothing.json"].Content); Require(manifest.Contains($"\"{Smoothing}\"") && manifest.Contains(HeadSmoothingLayer.DllName), manifest);
            Require(Build(On(tracked) with { HeadSmoothingToggleKey = "Off" }).LaunchEnvironment[HeadSmoothingLayer.HotkeyVariable] == "0:0", "no key");
            var monitor = Build(On(tracked) with { Desktop = true });
            Require(!monitor.Files.Any(Ours) && !monitor.LaunchEnvironment.ContainsKey(HeadSmoothingLayer.HotkeyVariable) && !Chain(monitor).Contains(Smoothing) && !DeploymentPlanner.LoadsOwnLayers((On(tracked) with { Desktop = true }).ForLaunch(), plain, true), "Optimizations only");
            Throws<InvalidDataException>(() => Build(On(tracked), null, all with { HeadSmoothingDll = null }));
            // Loaded by Launch DCS alone, so a DCS started without it has to say so.
            bool Missed(VrProfile p) => LaunchNotice.Parts(p).Any(part => part.Name == "Head smoothing");
            Require(Missed(On(new() { QuadViews = QuadProvider.PimaxNative })) && !Missed(tracked) && !Missed(On(tracked) with { Desktop = true }), "DCS started without Launch DCS");
        });
        Test("Head smoothing: the shipped layer is checked before it is planned, its values change while DCS runs, its switch waits for the next launch, and Back to stock DCS leaves nothing of it", () =>
        {
            var f = E2e("smoothing-live"); var inventory = E2eInventory(f); var before = E2eTree(f, "game", "sg");
            var draft = ProfileValidation.ResolveFeatures(On(new() { Id = "smoothing", Name = "Smoothing", QuadViews = QuadProvider.QuadViewsFoveated, RefreshFromHeadset = false, FoveaSource = FoveaSource.Profile }));
            Require(f.Service.SyncApplied(draft, inventory) is { Kind: LaunchSyncKind.Applied } && f.Service.SyncApplied(draft, inventory).Kind == LaunchSyncKind.Unchanged, "applied once");
            var ini = LiveEntry(f, HeadSmoothingLayer.IniName).Path; var folder = Path.GetDirectoryName(ini)!;
            LiveApplyResult Live(VrProfile p) => WhileDcsRuns(f, () => f.Service.ApplyLive(p, inventory));
            var applied = f.Service.ReadAppliedProfile()!; var tagged = LiveSettings.AvailableFields(applied.Profile, applied.Journal, inventory.DcsSettings);
            Require(tagged.Contains("headSmoothingStrength") && !tagged.Contains("headSmoothing") && !tagged.Contains("headSmoothingToggleKey"), string.Join(", ", tagged));
            var changed = draft with { HeadSmoothingStrength = 200, HeadSmoothingRotationBeta = 4, HeadSmoothingPosition = false };
            var live = Live(changed);
            Require(live.Waiting.Count == 0 && live.Applied.Count == 3 && live.Written.Select(Path.GetFileName).SequenceEqual([HeadSmoothingLayer.IniName]) && File.ReadAllText(ini) == HeadSmoothingLayer.Ini(changed), live.Message);
            foreach (var (name, p) in new[] { ("headSmoothing", changed with { HeadSmoothing = false }), ("headSmoothingToggleKey", changed with { HeadSmoothingToggleKey = "120:7" }) })
            {
                var waits = Live(p); Require(waits.Waiting.SequenceEqual([name]) && waits.Written.Count == 0 && File.ReadAllText(ini) == HeadSmoothingLayer.Ini(changed), name + ": " + waits.Message);
            }
            // The logs the layer writes go with it, also the one of a second DCS start.
            foreach (var log in new[] { "HeadSmoothing.log", "HeadSmoothing.4321.log" }) File.WriteAllText(Path.Combine(folder, log), "written by the layer");
            Require(f.Service.RestoreOriginals().Complete && !Directory.Exists(folder), "Back to stock DCS left " + folder);
            Require(E2eTree(f, "game", "sg").SequenceEqual(before), "DCS's folders are as they were"); E2eCheckClean(f, "Back to stock DCS");
            // Applied again, then launched without it: gone too.
            f.Service.SyncApplied(draft, inventory); f.Service.SyncApplied(draft with { HeadSmoothing = false }, inventory);
            Require(!File.Exists(ini) && !Directory.Exists(folder), "the next launch without it takes it out");
            File.AppendAllText(Path.Combine(f.Service.DistributionRoot, "components", HeadSmoothingLayer.FolderName, HeadSmoothingLayer.DllName), "changed");
            Throws<InvalidDataException>(() => f.Service.Preview(draft, inventory));
            f.Service.Preview(draft with { HeadSmoothing = false }, inventory);
        });
    }
}
