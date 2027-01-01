using DcsVr.Core;
using DcsVr.Core.Bindings;

namespace DcsVr.Tests;

/// <summary>Combinations over two controllers with buttons past 32 (winmm's limit), from the states DirectInput gives, and
/// what an earlier profile keeps.</summary>
static class BindingsAcrossDevicesTests
{
    const string Stick = "{11111111-0000-0000-0000-000000000000}", Throttle = "{22222222-0000-0000-0000-000000000000}";

    /// <summary>One controller as the reader sees it, its buttons pressed by number from 1.</summary>
    sealed class Controller
    {
        private readonly byte[] _state = new byte[DeviceTracker.StateBytes];
        public DeviceTracker Tracker { get; }
        public Controller(string guid, string name)
        {
            Tracker = new(new(guid, name, DeviceTracker.MaxButtons, 0));
            for (var hat = 0; hat < DeviceTracker.MaxHats; hat++) BitConverter.TryWriteBytes(_state.AsSpan(hat * 4), uint.MaxValue);
            Tracker.Update(_state);
        }
        public BindingInput Input(int button) => BindingInput.OfButton(Tracker.Device.Guid, Tracker.Device.Name, button - 1);
        public InputChange Set(int button, bool down) { _state[DeviceTracker.MaxHats * 4 + button - 1] = (byte)(down ? 0x80 : 0); return Tracker.Update(_state).Single(); }
    }

    public static void Register(Action<string, Action> test, Action<bool, string> require, string root, string repository)
    {
        test("Bindings: a modifier on the stick and a button past 32 on the throttle are one combination", () =>
        {
            Controller stick = new(Stick, "Stick"), throttle = new(Throttle, "Throttle");
            KeyBinding[] all = [new("engineToggleKey", [stick.Input(37), throttle.Input(51)]), new("diagnosticOverlayKey", [throttle.Input(51)]), new("audioToggleKey", [stick.Input(128), throttle.Input(33)])];
            string Completed(InputChange change) => string.Join(" ", BindingMatcher.Completed(all, change, _ => false,
                [.. stick.Tracker.Held(), .. throttle.Tracker.Held()], [stick.Tracker.Device, throttle.Tracker.Device]).Select(b => b.Action));
            require(Completed(throttle.Set(51, true)) == "diagnosticOverlayKey", "Button 51 alone."); require(Completed(throttle.Set(51, false)) == "", "Let go.");
            require(Completed(stick.Set(37, true)) == "" && Completed(throttle.Set(51, true)) == "engineToggleKey", "Button 37 of the stick, then 51 of the throttle.");
            throttle.Set(51, false); stick.Set(37, false);
            // The same numbers the other way round are other buttons, and so is the one 32 lower.
            stick.Set(51, true); require(Completed(throttle.Set(37, true)) == "", "The numbers of the other device."); stick.Set(51, false); throttle.Set(37, false);
            stick.Set(5, true); require(Completed(throttle.Set(19, true)) == "", "32 lower on both."); stick.Set(5, false); throttle.Set(19, false);
            stick.Set(128, true); require(Completed(throttle.Set(33, true)) == "audioToggleKey", "The last button and the first past 32.");
        });

        test("Bindings: two buttons that one look finds pressed complete their combination once", () =>
        {
            var stick = new Controller(Stick, "Stick"); KeyBinding[] all = [new("engineToggleKey", [stick.Input(3), stick.Input(5)])];
            var state = new byte[DeviceTracker.StateBytes]; for (var hat = 0; hat < DeviceTracker.MaxHats; hat++) BitConverter.TryWriteBytes(state.AsSpan(hat * 4), uint.MaxValue);
            state[DeviceTracker.MaxHats * 4 + 2] = state[DeviceTracker.MaxHats * 4 + 4] = 0x80;
            var changes = stick.Tracker.Update(state); require(changes.Count == 2, "Both in one look.");
            var times = changes.Select((change, i) => BindingMatcher.Completed(all, change, _ => false, BindingMatcher.HeldAt([.. stick.Tracker.Held()], [.. changes.Skip(i + 1).Select(c => c.Input)]), [stick.Tracker.Device]).Count);
            require(times.SequenceEqual([0, 1]), "Completed " + string.Join(" and ", times) + " times.");
        });

        test("Bindings: AltGr is Alt, recorded and pressed, and works a key with Ctrl and Alt too", () =>
        {
            var keyboard = new KeyboardTracker(); var capture = new BindingCapture(); var last = default(InputChange?);
            void Apply(int vk, int scan, int flags) { last = keyboard.Apply(vk, scan, flags); if (last is { } change) capture.Apply(change); }
            string Completed(params int[] keys) => string.Join(" ", BindingMatcher.Completed([new("engineToggleKey", [.. keys.Select(BindingInput.OfKey)])], last!.Value, keyboard.Held, [], [], keyboard.AltGr).Select(b => b.Action));
            // As Windows sends it: a Left Ctrl of its own, then Right Alt; then F9.
            Apply(0x11, 0x1D, 0); Apply(0x12, 0x38, 2); require(keyboard.AltGr && !keyboard.Held(BindingKeys.Control) && keyboard.Held(BindingKeys.Alt), "AltGr holds Alt alone."); Apply(0x78, 0x43, 0);
            require(Completed(BindingKeys.Alt, 0x78) != "" && Completed(BindingKeys.Control, BindingKeys.Alt, 0x78) != "" && Completed(BindingKeys.Control, 0x78) == "" && Completed(0x78) == "" && Completed(BindingKeys.Alt, BindingKeys.Shift, 0x78) == "", "What AltGr+F9 works.");
            Apply(0x78, 0x43, 1); require(capture.Done && string.Join(" + ", capture.Inputs) == "Alt + F9", "Recorded: " + string.Join(" + ", capture.Inputs));
            Apply(0x11, 0x1D, 1); Apply(0x12, 0x38, 3); require(!keyboard.Held(BindingKeys.Control) && !keyboard.Held(BindingKeys.Alt), "Let go.");
            // Left Ctrl with Left Alt, and Right Ctrl with AltGr, are Ctrl and Alt.
            Apply(0x11, 0x1D, 0); Apply(0x12, 0x38, 0); require(!keyboard.AltGr && keyboard.Held(BindingKeys.Control), "Ctrl+Alt."); Apply(0x12, 0x38, 2); require(!keyboard.AltGr, "Both Alts."); keyboard.Clear();
            Apply(0x11, 0x1D, 2); Apply(0x11, 0x1D, 0); Apply(0x12, 0x38, 2); require(!keyboard.AltGr && keyboard.Held(BindingKeys.Control), "Right Ctrl with AltGr.");
        });

        test("Bindings: with another window in front only Shift with Ctrl or Alt is meant for DCS", () =>
        {
            bool Elsewhere(params BindingInput[] inputs) => BindingsRuntime.ForDcs(new("engineToggleKey", inputs), 7, 8);
            BindingInput ctrl = BindingInput.OfKey(BindingKeys.Control), shift = BindingInput.OfKey(BindingKeys.Shift), e = BindingInput.OfKey(0x45), button = BindingInput.OfButton(Stick, "Stick", 2);
            require(Elsewhere(ctrl, shift, e) && Elsewhere(ctrl, shift, button) && !Elsewhere(ctrl, e) && !Elsewhere(shift, button) && !Elsewhere(button), "Another window in front.");
            require(BindingsRuntime.ForDcs(new("engineToggleKey", [button]), 8, 8), "DCS in front.");
        });

        test("Bindings: a key set to a combination in flight keeps the key it has until the next launch", () =>
        {
            VrProfile now = new() { EngineToggleKey = "122:6", ColorModeKey = "130:0" };
            string Waiting(VrProfile draft) => string.Join(" ", ControlService.WaitingCombinations(draft, now));
            require(Waiting(now) == "" && Waiting(now with { EngineToggleKey = "121:6" }) == "", "No other combination.");
            require(Waiting(now with { EngineToggleKey = "129:0" }) == "engineToggleKey" && Waiting(now with { ColorModeKey = "130:1" }) == "colorModeKey", "A combination, new or with another modifier.");
            require(Waiting(now with { EngineToggleKey = "129:0", ColorModeKey = "122:6" }) == "", "Its key is another function's now.");
        });

        test("Bindings: a diagnostic package does not name the pilot's own sounds", () =>
        {
            var file = BindingsFile.Empty.With("engineToggleKey", [BindingInput.OfButton(Stick, "Stick", 2)], new Dictionary<string, string> { ["on"] = "file:A name.wav", ["off"] = "low" });
            var text = BindingSounds.WithoutNames(JsonData.Serialize(file)); require(!text.Contains("A name") && text.Contains("file:(own sound)") && text.Contains("\"low\"") && text.Contains("Stick"), text);
        });

        test("Bindings: the keys and joystick buttons of an earlier profile stay as they are", () =>
        {
            var earlier = new VrProfile { DiagnosticOverlayKey = "joy:044F:0402:5", FrameGenModeKey = "joy:044F:0404:32", EngineToggleKey = "122:6", NeuralToggleKey = "Ctrl+Alt+Shift+F12", ColorModeKey = "Off" };
            var read = JsonData.Deserialize<VrProfile>(JsonData.Serialize(earlier));
            var file = BridgeAction.All.Aggregate(BindingsFile.Empty, (f, action) => f.With(action.Id, [BindingInput.OfButton(Stick, "Stick", 50)]));
            foreach (var action in BridgeAction.All)
                require(action.Key(read) == action.Key(earlier), $"{action.Id}: {action.Key(read)}, not {action.Key(earlier)}");
            require(file.ActiveIn(read).Count == 0, "A combination of this PC took the place of a key of the profile.");
            require(file.ActiveIn(read with { EngineToggleKey = "129:0" }).Select(b => b.Action).SequenceEqual(["engineToggleKey"]), "Only the key that was changed uses its combination.");
        });
    }
}
