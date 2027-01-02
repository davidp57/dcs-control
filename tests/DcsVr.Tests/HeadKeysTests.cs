using System.Globalization;
using System.IO.MemoryMappedFiles;
using System.Text.RegularExpressions;
using DcsVr.Core;
using DcsVr.Core.Bindings;

namespace DcsVr.Tests;

/// <summary>The head view's keys: the app's side of their block against the layer's header, and how they and the kind of a
/// press are kept.</summary>
static class HeadKeysTests
{
    static BindingInput Button(int number) => BindingInput.OfButton("{22222222-0000-0000-0000-000000000000}", "Throttle", number - 1);

    public static void Register(Action<string, Action> test, Action<bool, string> require, string root, string repository)
    {
        test("Head view keys: the app and the layer have the same block", () =>
        {
            var header = File.ReadAllText(Path.Combine(repository, "native/head_view/dcsvr_head_keys.h"));
            string[] parts = [$"kMagic = 0x{HeadKeys.Magic:X}u;", $"kVersion = {HeadKeys.Version};", $"kActions = {HeadKeys.Actions};", $"sizeof(Block) == {HeadKeys.Size}", $"presses) == {HeadKeys.Presses}", $"held) == {HeadKeys.Held}",
                "L\"" + HeadKeys.NameOf(0)[..^1].Replace("\\", "\\\\") + "\"", "pivot = 0;", "set_origin = 1;", "release_origin = 2;", "snap_view_1 = 8;"];
            foreach (var part in parts) require(header.Contains(part, StringComparison.Ordinal), "The header differs: " + part);
            // The fields before the two lists, each of 32 bits, in the header's order.
            var block = header[header.IndexOf("struct Block {", StringComparison.Ordinal)..]; block = block[..block.IndexOf("};", StringComparison.Ordinal)];
            var fields = Regex.Matches(block, @"std::uint32_t (\w+)(?:\[(\w+)\])?;").Select(m => (Name: m.Groups[1].Value, Count: m.Groups[2].Value switch { "" => 1, "kActions" => HeadKeys.Actions, var n => int.Parse(n, CultureInfo.InvariantCulture) })).ToArray();
            int At(string name) => 4 * fields.TakeWhile(f => f.Name != name).Sum(f => f.Count);
            require(fields.Sum(f => f.Count) * 4 == HeadKeys.Size && At("magic") == 0 && At("version") == HeadKeys.VersionAt && At("size") == HeadKeys.SizeAt && At("writerPid") == HeadKeys.WriterPid && At("generation") == HeadKeys.Generation && At("beat") == HeadKeys.BeatAt && At("presses") == HeadKeys.Presses && At("held") == HeadKeys.Held, "The places of the fields.");
            var timeout = int.Parse(Regex.Match(header, @"kBeatTimeoutMs = (\d+);").Groups[1].Value, CultureInfo.InvariantCulture); require(timeout >= 4 * HeadKeys.BeatMilliseconds, "A beat may come late.");
            require(HeadViewAction.All.Select(a => a.Index).SequenceEqual([0, 1, 2, 3, .. Enumerable.Range(8, 16)]) && HeadViewAction.Find("headSnapView16")?.Index == 23 && HeadViewAction.Find("headSnapView17") is null, "The places of the actions.");
            require(HeadViewAction.All.All(a => BridgeAction.Find(a.Id) is null), "An action of both kinds.");
        });

        test("Head view keys: each press counts, held lasts as long as one of its keys, and the end lets go", () =>
        {
            var path = Path.Combine(root, "head-keys.bin"); File.WriteAllBytes(path, [.. Enumerable.Repeat((byte)7, HeadKeys.Size)]);
            MemoryMappedFile Shared() => MemoryMappedFile.CreateFromFile(new FileStream(path, FileMode.Open, FileAccess.ReadWrite, FileShare.ReadWrite), null, 0, MemoryMappedFileAccess.ReadWrite, HandleInheritability.None, false);
            using var other = Shared(); using var layer = other.CreateViewAccessor(0, HeadKeys.Size);
            uint U(int at) => layer.ReadUInt32(at);
            var generation = U(HeadKeys.Generation); var pivot = HeadViewAction.Find("headPivot")!; var view = HeadViewAction.Find("headSnapView2")!; int press = HeadKeys.Presses + 4 * 9, held = HeadKeys.Held + 4 * 9;
            using (var keys = HeadKeys.Of(Shared()))
            {
                require(U(0) == HeadKeys.Magic && U(HeadKeys.VersionAt) == 1 && U(HeadKeys.SizeAt) == HeadKeys.Size && U(HeadKeys.WriterPid) == Environment.ProcessId && U(HeadKeys.Generation) == generation + 1, "Taken over from another app.");
                require(Enumerable.Range(0, 2 * HeadKeys.Actions).All(i => U(HeadKeys.Presses + 4 * i) == 0), "Nothing is left of it.");
                keys.Set(view, true); require(U(press) == 1 && U(held) == 1, "Down."); keys.Set(view, true); keys.Set(view, false); require(U(press) == 2 && U(held) == 1, "Two keys of one view, one let go.");
                keys.Set(view, false); require(U(held) == 0 && U(press) == 2, "Both."); keys.Set(view, false); keys.Set(view, true); require(U(held) == 1, "One that was down before this DCS.");
                var beat = U(HeadKeys.BeatAt); for (var now = 1000L; now <= 2000; now += 15) keys.Beat(now); require(U(HeadKeys.BeatAt) - beat is >= 9 and <= 11, "Ten beats a second, " + (U(HeadKeys.BeatAt) - beat));
                keys.Set(pivot, true); require(U(HeadKeys.Presses) == 1 && U(HeadKeys.Held) == 1, "Pivot.");
            }
            require(U(HeadKeys.Held) == 0 && U(held) == 0 && U(press) == 3, "Held after the app's end.");
            if (!OperatingSystem.IsWindows()) return;
            using var named = HeadKeys.Open(-7)!; using var found = MemoryMappedFile.OpenExisting(HeadKeys.NameOf(-7)); using var seen = found.CreateViewAccessor(0, HeadKeys.Size); require(seen.ReadUInt32(0) == HeadKeys.Magic, "The block by its name.");
        });

        test("Head view keys: with another window in front only Shift with Ctrl or Alt counts, and letting go always does", () =>
        {
            using var file = MemoryMappedFile.CreateNew(null, HeadKeys.Size); using var keys = HeadKeys.Of(file); using var view = file.CreateViewAccessor(0, HeadKeys.Size); // closed after the keys
            KeyBinding button = new("headPivot", [Button(3)]), combination = new("headPivot", [BindingInput.OfKey(BindingKeys.Control), BindingInput.OfKey(BindingKeys.Shift), BindingInput.OfKey(0x50)]);
            (uint, uint) Now() => (view.ReadUInt32(HeadKeys.Presses), view.ReadUInt32(HeadKeys.Held));
            require(!BindingsRuntime.HandToHeadView(keys, button, true, 7, 8) && Now() == (0, 0), "Another window in front.");
            require(BindingsRuntime.HandToHeadView(keys, button, true, 8, 8) && Now() == (1, 1), "DCS in front.");
            require(BindingsRuntime.HandToHeadView(keys, button, false, 7, 8) && Now() == (1, 0), "Let go over another window.");
            require(BindingsRuntime.HandToHeadView(keys, combination, true, 7, 8) && Now() == (2, 1) && BindingsRuntime.HandToHeadView(null, combination, true, 7, 8), "Ctrl+Shift, and no block.");
        });

        test("Head view keys: the file keeps them with the kind of press and its times, and one without is written as before", () =>
        {
            var state = Path.Combine(root, "head-bindings"); var path = BindingsFile.PathIn(state);
            BindingsFile.Empty.With("engineToggleKey", [Button(3)]).Save(path); var before = File.ReadAllText(path);
            foreach (var word in new[] { "press", "headView", "longPressMs", "doublePressMs", "button\": null" }) require(!before.Contains(word, StringComparison.Ordinal), "Written without need: " + word);
            require(BindingsFile.Load(path) is { HeadView: null, Bindings: [{ Press: PressKind.Normal }] } plain && plain.Timings == new PressTimings(), "A file from before.");
            var file = (BindingsFile.Empty with { LongPressMs = 700, DoublePressMs = 5 }).With("engineToggleKey", [Button(3)], press: PressKind.Double).WithHeadView("headPivot", [Button(51)]).WithHeadView("headSnapView1", [Button(9), Button(51)], PressKind.Long).WithHeadView("headPivot", [Button(52)], PressKind.Long);
            file.Save(path); var read = BindingsFile.Load(path); var good = File.ReadAllText(path);
            require(string.Join("; ", read.Bindings.Concat(read.HeadView!).Select(b => $"{b.Action} {b}")) == "engineToggleKey Throttle: button 3 (double press); headSnapView1 Throttle: button 9 + Throttle: button 51 (long press); headPivot Throttle: button 52 (long press)", good);
            require(read.Timings == new PressTimings(700, 100), "The times, brought into their range.");
            require(read.With("engineToggleKey", null) is { HeadView.Count: 2, LongPressMs: 700 } && read.WithHeadView("headPivot", null).WithHeadView("headSnapView1", null).HeadView is null, "One taken out leaves the rest.");
            foreach (var bad in new[] { good.Replace("headPivot", "headNothing"), good.Replace("headPivot", "audioToggleKey"), good.Replace("\"Long\"", "\"Triple\""), good.Replace("\"Long\"", "2"), good.Replace("\"button\": 51", "\"button\": 600") })
            { require(bad != good, "Not changed."); File.WriteAllText(path, bad); var said = false; try { BindingsFile.Load(path); } catch (InvalidDataException) { said = true; } require(said, "Read without a word: " + bad); }

            // Their reader starts with DCS though no key of the profile asks for it.
            File.WriteAllText(path, good); var cli = Directory.CreateDirectory(Path.Combine(root, "head-cli")).FullName; File.WriteAllText(Path.Combine(cli, "DcsVr.Cli.exe"), "");
            var uses = new VrProfile { Pivot = true, SnapViews = true, SnapViewList = [new(1)] };
            require(BindingsRuntime.BuildStart(state, uses, 42, null, cli) is not null, "No reader for the head view's keys."); require(BindingsRuntime.BuildStart(state, new(), 42, null, cli) is null, "A reader for a head view that is off.");
            require(BindingsRuntime.BuildStart(state, uses with { SnapViewList = [new(7)] }, 42, null, cli) is not null, "A view can be added in flight, and the reader starts only with DCS.");
            read.WithHeadView("headPivot", null).WithHeadView("headSnapView1", null).Save(path); require(BindingsRuntime.BuildStart(state, uses, 42, null, cli) is null, "A reader for nothing.");
        });
    }
}
