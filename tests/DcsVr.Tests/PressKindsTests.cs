// This Source Code Form is subject to the terms of the Mozilla Public License, v. 2.0. If a copy of the MPL was not
// distributed with this file, You can obtain one at https://mozilla.org/MPL/2.0/.
//
// The cases and their times are those of VectorXR by DienerTech LLC (https://github.com/DienerTech/vectorxr), from the
// modified version at https://github.com/davidp57/vectorxr, commit 5214335: layer/tests/input_press_kind_tests.cpp and the
// presses of input_modifier_tests.cpp. Written anew in C# for DCS Control, with cases of its own.
using DcsVr.Core.Bindings;

namespace DcsVr.Tests;

/// <summary>Long, double and held presses (PressTracker), looked at every 30 ms of a clock that is only counted.</summary>
static class PressKindsTests
{
    static readonly InputDevice Stick = new("{11111111-0000-0000-0000-000000000000}", "Stick", 32, 0), Throttle = new("{22222222-0000-0000-0000-000000000000}", "Throttle", 64, 0);
    static readonly BindingInput B = Button(Stick, 2), Shift = Button(Throttle, 7);
    static BindingInput Button(InputDevice device, int number) => BindingInput.OfButton(device.Guid, device.Name, number - 1);
    static KeyBinding On(PressKind press, params BindingInput[] inputs) => new("engineToggleKey", inputs) { Press = press };
    static KeyBinding On(params BindingInput[] inputs) => On(PressKind.Normal, inputs);

    /// <summary>An input held from <paramref name="From"/> until just before <paramref name="To"/>.</summary>
    readonly record struct Hold(BindingInput Input, int From, int To);

    sealed class Bench
    {
        private readonly List<BindingInput> _held = [];
        private readonly List<string>[] _downs;
        private readonly IReadOnlyList<KeyBinding> _bindings;
        public PressTracker Tracker { get; }
        public int Now;
        public Bench(IReadOnlyList<KeyBinding> bindings, PressTimings? timings = null)
        {
            _bindings = bindings; _downs = [.. bindings.Select(_ => new List<string>())];
            Tracker = new((binding, down) =>
            {
                var downs = _downs[Enumerable.Range(0, bindings.Count).First(i => ReferenceEquals(bindings[i], binding))];
                if (down) downs.Add($"{Now}-"); else downs[^1] += Now;
            });
            Tracker.Set(bindings, timings ?? new());
        }
        /// <summary>When each binding was down, as "from-to"; "from-" is still down.</summary>
        public string this[int binding] => string.Join(" ", _downs[binding]);
        public void Change(BindingInput input, bool down)
        {
            _held.RemoveAll(input.Same); if (down) _held.Add(input);
            var change = new InputChange(input, down);
            Tracker.Apply(change, BindingMatcher.Completed(_bindings, change, key => _held.Any(h => h.Key == key), _held, [Stick, Throttle]), Now);
        }
        /// <summary>The device goes away: it never says that its buttons were let go.</summary>
        public void Lose() => _held.Clear();
        public void Find(BindingInput input) => _held.Add(input);
        public void Tick() => Tracker.Tick(Now, input => _held.Any(input.Same));
        public Bench Run(int until, int step, params Hold[] holds)
        {
            for (; Now <= until; Now += step)
            {
                foreach (var input in holds.Select(h => h.Input).Distinct())
                {
                    var down = holds.Any(h => h.Input == input && Now >= h.From && Now < h.To);
                    if (down != _held.Any(input.Same)) Change(input, down);
                }
                Tick();
            }
            return this;
        }
    }

    public static void Register(Action<string, Action> test, Action<bool, string> require, string root, string repository)
    {
        void Is(string actual, string expected, string what) => require(actual == expected, $"{what}: \"{actual}\", not \"{expected}\"");
        // B pressed during each of `presses`.
        Bench Poll(KeyBinding[] bindings, (int From, int To)[] presses, int until, int step = 30, PressTimings? timings = null) =>
            new Bench(bindings, timings).Run(until, step, [.. presses.Select(p => new Hold(B, p.From, p.To))]);
        KeyBinding normal = On(B), longB = On(PressKind.Long, B), doubleB = On(PressKind.Double, B);

        test("Press kinds: a normal press alone is down as its button is, at once", () =>
            Is(Poll([normal], [(100, 400)], 900)[0], "120-420", "alone"));

        test("Press kinds: a long press is down from the threshold, a shorter one is a normal press at the release", () =>
        {
            var held = Poll([normal, longB], [(0, 1000)], 1500); Is(held[1], "510-1020", "held 1 s: long"); Is(held[0], "", "held 1 s: normal");
            var tapped = Poll([normal, longB], [(0, 200)], 800); Is(tapped[1], "", "tapped: long"); Is(tapped[0], "210-330", "tapped: a pulse at the release, without waiting");
            // Let go past the threshold, before the long press was seen: one of the two acts.
            var boundary = Poll([normal, longB], [(0, 495)], 1000); Is(boundary[1], "", "let go at 495 ms: long"); Is(boundary[0], "510-630", "let go at 495 ms: normal");
            var shorter = Poll([normal, longB], [(0, 480)], 1000); Is(shorter[1], "", "let go at 480 ms: long"); Is(shorter[0], "480-600", "let go at 480 ms: normal");
            Is(Poll([longB], [(0, 300), (600, 1400)], 1800)[0], "1110-1410", "a long press alone");
        });

        test("Press kinds: a double press is down from the second press, one press waits for the time to be over", () =>
        {
            KeyBinding[] both = [normal, doubleB];
            var twice = Poll(both, [(0, 100), (250, 400)], 1200); Is(twice[1], "270-420", "twice: double"); Is(twice[0], "", "twice: normal");
            var once = Poll(both, [(0, 100)], 1200); Is(once[1], "", "once: double"); Is(once[0], "450-570", "once: normal, as the time is over");
            var late = Poll(both, [(0, 100), (500, 600)], 1500); Is(late[1], "", "too late: double"); Is(late[0], "450-570 930-1050", "too late: two normal presses");
            Is(Poll(both, [(0, 100), (200, 1500)], 2000)[1], "210-1500", "the second one held");
            var three = Poll(both, [(0, 60), (120, 180), (240, 300)], 1200); Is(three[1], "120-180", "three: one double"); Is(three[0], "630-750", "three: the third is a normal one");
        });

        test("Press kinds: normal, long and double on one button never act for one another", () =>
        {
            KeyBinding[] all = [normal, longB, doubleB];
            void Three(string what, (int, int)[] presses, int until, string expected) { var run = Poll(all, presses, until); Is($"{run[0]}|{run[1]}|{run[2]}", expected, what); }
            Three("tapped twice", [(0, 100), (250, 400)], 1200, "||270-420");
            Three("held", [(0, 900)], 1500, "|510-900|");
            Three("tapped", [(0, 100)], 1200, "450-570||");
            Three("a long press, then a tap: no double", [(0, 700), (800, 900)], 1800, "1230-1350|510-720|");
            Three("a tap, then held: the double held, not a long one", [(0, 100), (200, 1200)], 1800, "||210-1200");
        });

        test("Press kinds: holding a button that waits gives its normal function a pulse only", () =>
        {
            Is(Poll([normal, longB], [(0, 2000)], 2500)[0], "", "beside a long press"); Is(Poll([normal, doubleB], [(0, 2000)], 2600)[0], "2340-2460", "beside a double press");
        });

        test("Press kinds: another button, or the same with a modifier, does not make a button wait", () =>
            Is(Poll([normal, On(PressKind.Long, Shift, B), On(PressKind.Long, Button(Throttle, 2)), On(PressKind.Double, Button(Stick, 3))], [(100, 400)], 900)[0], "120-420", "nothing else on B itself"));

        test("Press kinds: with a modifier, each press is its own combination's", () =>
        {
            Bench Run(int until, params Hold[] holds) => new Bench([normal, On(Shift, B), On(PressKind.Long, Shift, B)]).Run(until, 30, holds);
            var alone = Run(900, new Hold(B, 100, 400)); Is(alone[0] + "|" + alone[1] + "|" + alone[2], "120-420||", "B alone, at once");
            var held = Run(1500, new(Shift, 0, 1100), new(B, 100, 1000)); Is(held[0] + "|" + held[1] + "|" + held[2], "||630-1020", "Shift, B held");
            var tapped = Run(900, new(Shift, 0, 600), new(B, 100, 250)); Is(tapped[0] + "|" + tapped[1] + "|" + tapped[2], "|270-390|", "Shift, B tapped");
        });

        test("Press kinds: the modifiers are read at the press and not after it", () =>
        {
            KeyBinding[] both = [normal, On(Shift, B)];
            var released = new Bench(both).Run(900, 30, new(Shift, 0, 300), new(B, 90, 600)); Is(released[0] + "|" + released[1], "|90-600", "Shift let go under B");
            var under = new Bench(both).Run(900, 30, new(B, 0, 600), new Hold(Shift, 150, 300)); Is(under[0] + "|" + under[1], "0-600|", "Shift tapped under B");
            var again = new Bench(both).Run(900, 30, new(Shift, 0, 300), new(B, 90, 210), new(B, 330, 450)); Is(again[0] + "|" + again[1], "330-450|90-210", "the next press reads it again");
            // Ctrl, Alt and Shift of the keyboard are never the button, also when they were recorded last.
            var key = new Bench([normal, On(B, BindingInput.OfKey(BindingKeys.Control))]).Run(600, 30, new(B, 0, 300), new Hold(BindingInput.OfKey(BindingKeys.Control), 90, 210)); Is(key[0] + "|" + key[1], "0-300|", "Ctrl tapped under B");
        });

        test("Press kinds: the order is free, and a modifier may have a function of its own", () =>
        {
            Is(new Bench([On(Shift, B)]).Run(900, 30, new(B, 0, 600), new(Shift, 90, 210), new(Shift, 300, 390))[0], "90-210 300-390", "the modifier last, twice");
            var own = new Bench([On(Shift), On(Shift, B), normal]).Run(900, 30, new(Shift, 0, 600), new(B, 90, 210), new(B, 300, 390)); Is(own[0] + "|" + own[1] + "|" + own[2], "0-600|90-210 300-390|", "a modifier with its own");
            // The button a moment before its modifier, which stays held: the press is over with the button, and the next ones count.
            Hold[] early = [new(Shift, 30, 900), new(B, 0, 150), new(B, 300, 390), new(B, 480, 600)];
            Is(new Bench([On(Shift, B)]).Run(1200, 30, early)[0], "30-150 300-390 480-600", "the button first, then tapped"); Is(new Bench([On(PressKind.Long, Shift, B)]).Run(1200, 30, early)[0], "", "no long press of the modifier");
        });

        test("Press kinds: a button held when its device is connected is no press", () =>
        {
            var bench = new Bench([normal, doubleB]); var device = new DeviceTracker(Stick); var state = new byte[DeviceTracker.StateBytes]; (int From, int To)[] presses = [(0, 400), (450, 550), (700, 800)];
            for (; bench.Now <= 1500; bench.Now += 30)
            {
                state[DeviceTracker.MaxHats * 4 + 1] = (byte)(presses.Any(p => bench.Now >= p.From && bench.Now < p.To) ? 0x80 : 0);
                foreach (var change in device.Update(state)) if (change.Input.Same(B)) bench.Change(change.Input, change.Down);
                bench.Tick();
            }
            Is(bench[1], "720-810", "the two presses after it are the double one"); Is(bench[0], "", "no normal press");
        });

        test("Press kinds: looked at seldom, a press is still one press", () =>
            Is(Poll([normal, longB], [(0, 200)], 1200, 150)[0], "300-450", "every 150 ms"));

        test("Press kinds: two presses while the first one's pulse is still down are two", () =>
            Is(Poll([normal, longB], [(0, 30), (60, 90)], 600)[0], "30-90 90-210", "quick taps"));

        test("Press kinds: what is held goes up when its device is gone, and nothing is pressed by that", () =>
        {
            Bench Lost(int after, params KeyBinding[] bindings) { var bench = new Bench(bindings); bench.Change(B, true); bench.Tick(); for (bench.Now = 15; bench.Now <= 1500; bench.Now += 15) { if (bench.Now == after) bench.Lose(); bench.Tick(); } return bench; }
            Is(Lost(300, normal)[0], "0-405", "a normal press"); Is(Lost(900, normal, longB)[1], "510-1005", "a long press");
            var early = Lost(300, normal, longB); Is(early[0] + "|" + early[1], "|", "before it was known which press it is");
            Is(Lost(495, longB)[0], "", "gone just before it was long");
            var half = new Bench([normal, doubleB]).Run(90, 30, new Hold(B, 0, 60)); half.Change(B, true); half.Lose(); half.Run(900, 30); Is(half[0] + "|" + half[1], "|120-240", "in the second press");
            // The devices are listed again: gone for a moment, and no event tells that it is held still.
            var listed = new Bench([normal]); listed.Change(B, true); listed.Tick(); listed.Lose(); listed.Now = 60; listed.Tick(); listed.Find(B); listed.Now = 90; listed.Tick(); listed.Now = 5000; listed.Tick(); Is(listed[0], "0-", "gone for less than a moment");
            // That listing takes its time, and the first look after it finds the device not read yet.
            var slow = new Bench([normal]); slow.Change(B, true); slow.Tick(); slow.Lose(); slow.Now = 400; slow.Tick(); slow.Find(B); slow.Now = 415; slow.Tick(); slow.Now = 5000; slow.Tick(); Is(slow[0], "0-", "a slow listing");
        });

        test("Press kinds: other combinations or the end let everything go, and what is still held waits for its next press", () =>
        {
            var bench = new Bench([normal, On(PressKind.Double, Button(Stick, 3))]); bench.Change(B, true); bench.Change(Button(Stick, 3), true); bench.Change(Button(Stick, 3), false); bench.Now = 200;
            bench.Tracker.Set(bench.Tracker.Bindings, new()); bench.Tick(); Is(bench[0], "0-200", "set again"); bench.Now = 1000; bench.Tick(); bench.Change(B, false); bench.Change(B, true); Is(bench[0], "0-200 1000-", "the next press");
            bench.Tracker.ReleaseAll(); bench.Tracker.ReleaseAll(); Is(bench[0], "0-200 1000-1000", "the end");
        });

        test("Press kinds: one button recorded before and after its device got another GUID is one button", () =>
        {
            var old = BindingInput.OfButton("{99999999-0000-0000-0000-000000000000}", Stick.Name, 1); KeyBinding[] recorded = [On(old), longB];
            var now = BindingMatcher.OnConnected(recorded, [Stick, Throttle]); Is(Poll([.. now], [(0, 1000)], 1500)[0], "", "the normal one waits");
            require(now[0].Inputs[0].Same(B) && ReferenceEquals(now[1], longB), "Only the old GUID is changed.");
            require(ReferenceEquals(BindingMatcher.OnConnected(now, [Stick]), now) && ReferenceEquals(BindingMatcher.OnConnected(now, []), now), "Nothing to change: the same list.");
            require(ReferenceEquals(BindingMatcher.OnConnected(recorded, [Stick with { Guid = "{A}" }, Stick with { Guid = "{B}" }]), recorded), "Two of that name: either, as before.");
        });

        test("Press kinds: the times are the pilot's", () =>
        {
            KeyBinding[] all = [normal, longB, doubleB]; var slow = new PressTimings(800, 500);
            var held = Poll(all, [(0, 700)], 2000, timings: slow); Is(held[0] + "|" + held[1], "1230-1350|", "700 ms is not long with 800");
            var apart = Poll(all, [(0, 100), (500, 600)], 2000, timings: slow); Is(apart[0] + "|" + apart[2], "|510-600", "400 ms apart is double with 500");
            require(PressTimings.Of(null, null) == new PressTimings(500, 300) && PressTimings.Of(700, 250) == new PressTimings(700, 250), "The defaults, or what is said.");
            require(PressTimings.Of(10, 99999) == new PressTimings(200, 1000) && PressTimings.Of(99999, 10) == new PressTimings(2000, 100), "Brought into 200-2000 and 100-1000 ms.");
            var file = BindingsFile.Empty.WithTime(PressKind.Long, 700); require(file.LongPressMs == 700 && file.DoublePressMs is null, "One kind's time is changed alone.");
            require(file.WithTime(PressKind.Double, 5).Timings == new PressTimings(700, 100) && file.WithTime(PressKind.Long, 500).LongPressMs is null && file.WithTime(PressKind.Normal, 5) == file, "In its range; the default is not written.");
        });
    }
}
