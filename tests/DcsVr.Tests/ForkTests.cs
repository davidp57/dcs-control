using DcsVr.Core;

namespace DcsVr.Tests;

/// <summary>This modified version next to the official DCS Control (docs/FORK.md): its own folders and names, no update
/// check, the copy of the official settings, and one of the two at a time in DCS.</summary>
static class ForkTests
{
    public static void Register()
    {
        Test("The fork's folders and Windows entry are its own, and the same in the app, the setup and installer.ps1", () =>
        {
            var local = Environment.GetFolderPath(Environment.SpecialFolder.LocalApplicationData);
            Require(ControlService.DefaultStateRoot == Path.Combine(local, "DcsControlFork"), ControlService.DefaultStateRoot);
            Require(ApplicationInstaller.DefaultDestination == Path.Combine(local, "Programs", "DcsControlFork"), ApplicationInstaller.DefaultDestination);
            Require(Fork.UninstallKey.EndsWith(@"\Uninstall\DcsControlFork", StringComparison.Ordinal) && LayerLocation.ProgramDataPrefix == "DcsControlFork-");
            Require(new Updates(Path.Combine(root, "fork/names")).DownloadRoot.EndsWith("DcsControlFork-update", StringComparison.Ordinal));
            // Source text: no test can install with these defaults on a PC in use.
            var setup = File.ReadAllText(Path.Combine(workspace, "native/setup/setup.cpp")); var script = File.ReadAllText(Path.Combine(workspace, "scripts/installer.ps1"));
            foreach (var name in new[] { @"\\Uninstall\\" + Fork.Id + "\"", @"\\Programs\\" + Fork.Id + "\"", @"\\" + Fork.Id + "-\"", @"\\" + Fork.DisplayName + ".lnk\"" }) Require(setup.Contains(name), "setup.cpp: " + name);
            foreach (var name in new[] { @"\Uninstall\" + Fork.Id + "'", "Programs/" + Fork.Id + "'", "$env:LOCALAPPDATA '" + Fork.Id + "'", "DisplayName = '" + Fork.DisplayName + "'", "'" + Fork.DisplayName + ".lnk'" }) Require(script.Contains(name), "installer.ps1: " + name);
            var official = new System.Text.RegularExpressions.Regex(@"(Uninstall|Programs|Local)[\\/]+DcsControl[""'\\]|LOCALAPPDATA 'DcsControl'|[\\']DCS Control\.lnk");
            Require(!official.IsMatch(setup) && !official.IsMatch(script), "a name of the official version is left: " + official.Match(setup).Value + official.Match(script).Value);
        });
        Test("The fork refuses to install into or uninstall from the official version's folder", () =>
        {
            var folder = Path.Combine(root, "fork/official app"); Make("fork/official app/DcsControl.exe", "official");
            var before = Fork.OfficialLocation;
            try
            {
                Fork.OfficialLocation = () => folder + Path.DirectorySeparatorChar;
                Throws<InvalidOperationException>(() => new ApplicationInstaller(folder).Install(ReleaseFixture("fork-official", "1", "fork")));
                Throws<InvalidOperationException>(() => new ApplicationInstaller(folder).Uninstall());
                Require(Directory.GetFileSystemEntries(folder).Length == 1 && File.ReadAllText(Path.Combine(folder, "DcsControl.exe")) == "official", "nothing was written there");
                Throws<InvalidOperationException>(() => Fork.RefuseOfficialFolder(Path.Combine(Environment.GetFolderPath(Environment.SpecialFolder.LocalApplicationData), "Programs", "DcsControl")));
                Fork.RefuseOfficialFolder(Path.Combine(root, "fork/own app"));
            }
            finally { Fork.OfficialLocation = before; }
        });
        Test("Without a test's own handler no update request can leave: the check says why, a download and going back are refused", () =>
        {
            var state = Path.Combine(root, "fork/updates"); var updates = new Updates(state, downloadRoot: Path.Combine(root, "fork/downloads"));
            foreach (var force in new[] { false, true }) Require(updates.Check(force).Result is { Update: null, Error: Fork.NoUpdates }, "the check, forced: " + force);
            Require(!Directory.Exists(state), "nothing is saved either");
            Throws<InvalidOperationException>(() => updates.Earlier(null).GetAwaiter().GetResult());
            const string Release = "https://github.com/NIGos/dcs-control/releases/download/v9.9.9-preview/DcsControl-9.9.9-preview-Setup.exe";
            var offered = new UpdateInfo("9.9.9-preview", "v9.9.9-preview", "", "", null, "DcsControl-9.9.9-preview-Setup.exe", Release, 1, Release + ".sig");
            Throws<InvalidOperationException>(() => updates.Download(offered).GetAwaiter().GetResult());
        });
        Test("The official version's settings are offered once and copied whole; its own files stay as they are", () =>
        {
            var (local, official, state) = Pc("import");
            Require(Fork.SettingsToOffer(state, local) is null, "nothing to copy");
            var profile = ProfileValidation.ResolveFeatures(new VrProfile { Id = "mine", Name = "Mine", EngineOptimizations = true, FrameGen = FrameGeneration.Nvidia });
            new DraftStore(official).Save(profile, null, null);
            AtomicFile.WriteText(Path.Combine(official, "settings.json"), "{\"updates\":false}");
            AtomicFile.WriteText(Path.Combine(official, "presets", "Night.json"), JsonData.Serialize(profile with { Name = "Night" }));
            AtomicFile.WriteText(Path.Combine(official, "presets", "active.txt"), "Night");
            AtomicFile.WriteText(Path.Combine(official, "originals", "baseline.json"), "{}"); AtomicFile.WriteText(Path.Combine(official, "app.log"), "log");
            var before = Tree(official);
            // The engine module's folder, written in flight, is no sign of an earlier start.
            Directory.CreateDirectory(Path.Combine(state, "resolve"));
            // Nor is the lock a look at the record of originals leaves, as the command line takes before the app's first start.
            AtomicFile.WriteText(Path.Combine(state, "originals", "originals.lock"), "");
            Require(Fork.SettingsToOffer(state, local) == official);
            Fork.ImportSettings(official, state);
            Require(Tree(official).SequenceEqual(before), "the official files are as they were");
            Require(JsonData.Serialize(new DraftStore(state).Load()!.Profile) == JsonData.Serialize(new DraftStore(official).Load()!.Profile), "the draft loads, the same");
            var presets = new PresetStore(state);
            Require(presets.List().SequenceEqual(["Night"]) && presets.Active == "Night" && JsonData.Deserialize<VrProfile>(File.ReadAllText(presets.PathOf("Night"))).Name == "Night", "the preset is there and active");
            Require(Directory.GetFileSystemEntries(Path.Combine(state, "originals")).Length == 1 && !File.Exists(Path.Combine(state, "app.log")), "the record of originals is never copied");
            Require(Fork.SettingsToOffer(state, local) is null, "asked once");
            var other = Path.Combine(local, "declined"); Fork.DeclineSettings(other); Require(Fork.SettingsToOffer(other, local) is null, "no is remembered");
        });
        Test("A copy of the official settings that fails leaves nothing half copied and is offered again", () =>
        {
            var (local, official, state) = Pc("import-fails");
            new DraftStore(official).Save(new(), null, null); AtomicFile.WriteText(Path.Combine(official, "presets", "A.json"), "{}");
            // What the command line leaves before the app's first start.
            AtomicFile.WriteText(Path.Combine(state, "migrations.json"), "ours"); AtomicFile.WriteText(Path.Combine(official, "migrations.json"), "theirs");
            using (new FileStream(Path.Combine(official, "presets", "A.json"), FileMode.Open, FileAccess.Read, FileShare.None))
                Throws<IOException>(() => Fork.ImportSettings(official, state));
            Require(Directory.GetFileSystemEntries(state).Select(Path.GetFileName).Order(StringComparer.Ordinal).SequenceEqual(["migrations.json", "official-settings.txt"])
                && File.ReadAllText(Path.Combine(state, "migrations.json")) == "ours", "as before the copy");
            // The app goes on and saves its own settings; the offer still comes back, and replaces nothing for good.
            AtomicFile.WriteText(Path.Combine(state, "settings.json"), "{}"); AtomicFile.WriteText(Path.Combine(state, "presets", "Own.json"), "{}");
            Require(Fork.SettingsToOffer(state, local) == official, "offered again");
            Fork.ImportSettings(official, state);
            Require(File.ReadAllText(Path.Combine(state, "migrations.json")) == "theirs" && File.Exists(Path.Combine(state, "draft.json")) && new PresetStore(state).List().SequenceEqual(["A"]), "copied");
            Require(File.Exists(Path.Combine(state, "before-official-settings", "presets", "Own.json")) && File.ReadAllText(Path.Combine(state, "before-official-settings", "migrations.json")) == "ours", "what was replaced is kept");
            Require(Fork.SettingsToOffer(state, local) is null, "then no more");
        });
        Test("What counts as the official version having changed DCS", () =>
        {
            var number = 0;
            string? Record(string file, string text)
            {
                var local = Path.Combine(root, "fork/records", (++number).ToString(System.Globalization.CultureInfo.InvariantCulture)); AtomicFile.WriteText(Path.Combine(local, file), text);
                var before = Tree(local); var found = Fork.OfficialRecord(local); Require(Tree(local).SequenceEqual(before), "read only"); return found;
            }
            const string Baseline = @"DcsControl\originals\baseline.json", Applied = "{\"files\":[{}],\"state\":\"applied\"}";
            Require(Record(Baseline, Applied) is not null, "applied");
            Require(Record(Baseline, "{\"files\":[{}],\"state\":\"restoring\"}") is not null, "a restore that did not finish");
            Require(Record(Baseline + ".prev", Applied) is not null, "only the record's previous copy is left");
            Require(Record(@"DcsVrControl\originals\baseline.json", Applied) is not null, "the folder's earlier name");
            Require(Record(Baseline, "not json") is not null && Record(Baseline, "{}") is not null, "a record nobody can read");
            Require(Record(@"DcsControl\transactions\a\journal.json", "{\"status\":\"applied\"}") is not null, "a journal from before the record");
            Require(Record(Baseline, "{\"files\":[],\"state\":\"clean\"}") is null, "back to stock");
            Require(Record(Baseline, "{\"files\":[{}],\"state\":\"clean\"}") is null, "originals kept for a folder that is gone");
            var both = Path.Combine(root, "fork/records/both"); AtomicFile.WriteText(Path.Combine(both, @"DcsVrControl\originals\baseline.json"), Applied);
            AtomicFile.WriteText(Path.Combine(both, @"DcsControl\resolve\DCS.exe-1.json"), "{}"); Require(Fork.OfficialRecord(both) is not null, "the official version still uses the earlier folder");
            AtomicFile.WriteText(Path.Combine(both, Baseline), "{\"files\":[],\"state\":\"clean\"}"); Require(Fork.OfficialRecord(both) is null, "a folder the official version no longer uses never blocks for good");
            Require(Record(@"DcsControl\transactions\a\journal.json", "{\"status\":\"restored\"}") is null && Record(@"DcsControl\draft.json", "{}") is null, "nothing applied");
        });
        Test("While the official version has changed DCS the fork writes nothing; after its Back to stock the fork applies and restores", () =>
        {
            var (local, official, state) = Pc("beside"); var (exe, options, inventory) = Dcs("beside");
            var theirs = new ControlService(root, official); var ours = new ControlService(root, state) { OfficialIn = local };
            var stock = Tree(Path.Combine(root, "fork/beside/dcs"));
            theirs.Apply(theirs.Preview(new(), inventory));
            var applied = Tree(Path.Combine(root, "fork/beside/dcs")); var record = Tree(Path.Combine(official, "originals"));
            Require(!applied.SequenceEqual(stock), "the official version changed DCS");
            var plan = ours.Preview(new(), inventory);
            Throws<InvalidOperationException>(() => ours.Apply(plan));
            Throws<InvalidOperationException>(() => ours.SyncApplied(new(), inventory));
            Throws<InvalidOperationException>(() => ours.ApplyLive(new(), inventory));
            Require(ours.LeftoverFiles(exe, options).Count == 0, "its files are not leftovers");
            Require(ours.RestoreOriginals(exe, options) is { Complete: true, LeftInPlace: Fork.NothingOfOurs }, "nothing of the fork's to put back: it can be uninstalled");
            Require(Tree(Path.Combine(root, "fork/beside/dcs")).SequenceEqual(applied) && Tree(Path.Combine(official, "originals")).SequenceEqual(record), "DCS and the official record are untouched");
            Require(theirs.RestoreOriginals(exe, options).Complete && Tree(Path.Combine(root, "fork/beside/dcs")).SequenceEqual(stock), "stock");
            ours.Apply(ours.Preview(new(), inventory));
            Require(ours.Originals.Status().State == "applied" && !Tree(Path.Combine(root, "fork/beside/dcs")).SequenceEqual(stock), "the fork applies");
            Require(ours.RestoreOriginals(exe, options).Complete && Tree(Path.Combine(root, "fork/beside/dcs")).SequenceEqual(stock), "and gives stock back");
        });
        Test("The official version applied over the fork: undone in the reverse order, DCS's originals come back", () =>
        {
            var (local, official, state) = Pc("over"); var (exe, options, inventory) = Dcs("over");
            var theirs = new ControlService(root, official); var ours = new ControlService(root, state) { OfficialIn = local };
            var stock = Tree(Path.Combine(root, "fork/over/dcs"));
            ours.Apply(ours.Preview(new(), inventory)); theirs.Apply(theirs.Preview(new(), inventory));
            var both = Tree(Path.Combine(root, "fork/over/dcs"));
            Throws<InvalidOperationException>(() => ours.RestoreOriginals(exe, options));
            Require(Tree(Path.Combine(root, "fork/over/dcs")).SequenceEqual(both) && ours.Originals.Status().Count > 0, "refused, with the fork's originals kept");
            Require(theirs.RestoreOriginals(exe, options).Complete && ours.RestoreOriginals(exe, options).Complete);
            Require(Tree(Path.Combine(root, "fork/over/dcs")).SequenceEqual(stock), "stock again");
        });
        Test("In that order a file both versions replaced comes back too, also when the official one takes the fork's copy for its own", () =>
        {
            foreach (var known in new[] { false, true })
            {
                var folder = "fork/file-" + known; var path = Make(folder + "/dxgi.dll", "another program's file"); var created = Path.Combine(root, folder, "new.dll");
                var ours = new OriginalsStore(Path.Combine(root, folder, "ours")); ours.Apply(Plan("fork", Write(path, "fork"), Write(created, "fork")));
                var hashes = known ? new HashSet<string> { Hashing.FileSha256(path) } : [];
                var theirs = new OriginalsStore(Path.Combine(root, folder, "theirs"), ownHashes: () => hashes); theirs.Apply(Plan("official", Write(path, "official"), Write(created, "official")));
                Require(theirs.RestoreOriginals().Complete && ours.RestoreOriginals().Complete && File.ReadAllText(path) == "another program's file" && !File.Exists(created), "the fork's copy known: " + known);
            }
        });
    }

    /// <summary>A %LOCALAPPDATA% of its own, with the two versions' state folders in it (not created).</summary>
    private static (string Local, string Official, string State) Pc(string name)
    {
        var local = Path.GetFullPath(Path.Combine(root, "fork", name, "local")); Directory.CreateDirectory(local);
        return (local, Path.Combine(local, "DcsControl"), ControlService.StateRootIn(local));
    }

    private static (string Exe, string Options, InventorySnapshot Inventory) Dcs(string name)
    {
        var exe = Make($"fork/{name}/dcs/bin/DCS.exe", "Never execute this fixture"); var options = Make($"fork/{name}/dcs/saved/Config/options.lua", Lua);
        Make($"fork/{name}/runtime.dll", "Never load this fixture"); var runtime = Make($"fork/{name}/runtime.json", "{\"runtime\":{\"library_path\":\"runtime.dll\"}}");
        return (exe, options, new() { DcsExecutable = exe, OptionsPath = options, PimaxRuntime = runtime });
    }

    /// <summary>Every file below a folder with its hash.</summary>
    private static string[] Tree(string folder) =>
        [.. Directory.EnumerateFiles(folder, "*", SearchOption.AllDirectories).Order(StringComparer.Ordinal).Select(file => Path.GetRelativePath(folder, file) + " " + Hashing.FileSha256(file))];
}
