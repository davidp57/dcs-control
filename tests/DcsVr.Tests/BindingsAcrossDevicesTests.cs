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
