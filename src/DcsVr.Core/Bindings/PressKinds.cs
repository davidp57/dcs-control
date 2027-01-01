// This Source Code Form is subject to the terms of the Mozilla Public License, v. 2.0. If a copy of the MPL was not
// distributed with this file, You can obtain one at https://mozilla.org/MPL/2.0/.
//
// The rules of long and double presses are those of VectorXR by DienerTech LLC (https://github.com/DienerTech/vectorxr), from
// the modified version at https://github.com/davidp57/vectorxr, commit 5214335: layer/src/input_press_kinds.cpp and
// input_modifiers.cpp. Written anew in C# for DCS Control: told of each change instead of asked at every look, with the
// combinations of DCS Control and a rule for an input that goes away.
namespace DcsVr.Core.Bindings;

/// <summary>How a combination is pressed. One combination can have a function for each.</summary>
public enum PressKind { Normal, Long, Double }

/// <summary>From when a press is a long one, and how soon after the first a second press makes a double one.</summary>
public sealed record PressTimings(int LongMilliseconds = PressTimings.DefaultLong, int DoubleMilliseconds = PressTimings.DefaultDouble)
{
    public const int DefaultLong = 500, ShortestLong = 200, LongestLong = 2000, DefaultDouble = 300, ShortestDouble = 100, LongestDouble = 1000;

    /// <summary>What a file says, brought into the range; null is the default.</summary>
    public static PressTimings Of(int? longPress, int? doublePress) => new(
        Math.Clamp(longPress ?? DefaultLong, ShortestLong, LongestLong), Math.Clamp(doublePress ?? DefaultDouble, ShortestDouble, LongestDouble));
}

/// <summary>Which function a press is for, and for how long it is held:
/// <list type="bullet">
/// <item>a long press is down from the threshold until the release;</item>
/// <item>a double press is down from its second press until that is let go;</item>
/// <item>a normal press on a combination that also has one of those waits until it is known which press it was: for the
/// release, or for the end of the double press's time. Then it is down for a short pulse;</item>
/// <item>a normal press on any other combination is down as its buttons are, at once.</item>
/// </list>
/// The press ends with the input that went down last, or with the button (<see cref="KeyBinding.Button"/>) when a modifier was
/// that one. The others count at the press only, so a modifier let go first changes nothing. Not for several threads.</summary>
/// <param name="changed">Told when a function goes down (true) and when it goes up (false).</param>
public sealed class PressTracker(Action<KeyBinding, bool> changed)
{
    /// <summary>How long a normal press that had to wait is down: long enough for a layer that looks once an image.</summary>
    internal const int PulseMilliseconds = 100;
    /// <summary>How long an input may be missing before its press is dropped, from the first look without it: listing the
    /// devices again, as Windows asks at each one connected, takes them all away for a moment, and no look comes meanwhile.</summary>
    internal const int LostMilliseconds = 100;

    /// <summary>One combination with its functions, and the press under way or the last one.</summary>
    private sealed class Combination(KeyBinding[] all)
    {
        public readonly KeyBinding First = all[0];
        public readonly KeyBinding[] Normal = Of(all, PressKind.Normal), Long = Of(all, PressKind.Long), Double = Of(all, PressKind.Double);
        public bool Waits => Long.Length > 0 || Double.Length > 0;

        /// <summary>The input whose press this is; null while it is up.</summary>
        public BindingInput? By;
        public long PressedAt, ReleasedAt;
        public long? MissingSince;
        public bool Second, LongTaken;
        /// <summary>The last press was a short, first one: another soon after it makes a double press.</summary>
        public bool CanDouble;
        public long? PulseFrom;

        private static KeyBinding[] Of(KeyBinding[] all, PressKind kind) => [.. all.Where(b => b.Press == kind)];
    }

    private Combination[] _combinations = [];
    private PressTimings _timings = new();

    public IReadOnlyList<KeyBinding> Bindings { get; private set; } = [];

    /// <summary>Other combinations or times. Whatever is down goes up, and a button still held does nothing until it is pressed again.</summary>
    public void Set(IReadOnlyList<KeyBinding> bindings, PressTimings timings)
    {
        ReleaseAll();
        Bindings = bindings; _timings = timings;
        var groups = new List<List<KeyBinding>>();
        foreach (var binding in bindings)
            if (groups.Find(g => g[0].SameInputs(binding)) is { } group) group.Add(binding); else groups.Add([binding]);
        _combinations = [.. groups.Select(g => new Combination([.. g]))];
    }

    /// <summary>An input went down or up.</summary>
    /// <param name="completed">The combinations it completes (<see cref="BindingMatcher.Completed"/>).</param>
    public void Apply(InputChange change, IReadOnlyList<KeyBinding> completed, long now)
    {
        if (!change.Down)
        {
            foreach (var one in _combinations) if (one.By is { } by && (by.Same(change.Input) || one.First.Button.Same(change.Input))) Release(one, now);
            return;
        }
        // Decided for all of them before the first is pressed.
        foreach (var one in _combinations.Where(c => c.By is null && completed.Any(c.First.SameInputs) && !ButtonTaken(c)).ToArray())
            Press(one, change.Input, now);
    }

    /// <summary>Called often, also when nothing changed: the times run here.</summary>
    /// <param name="held">Whether an input is held now. One that is not and never said so went away: its press counts as none.</param>
    public void Tick(long now, Func<BindingInput, bool> held)
    {
        foreach (var one in _combinations)
        {
            if (one.By is { } by)
            {
                if (held(by) && held(one.First.Button))
                {
                    one.MissingSince = null;
                    if (!one.Second && !one.LongTaken && one.Long.Length > 0 && now - one.PressedAt >= _timings.LongMilliseconds) { one.LongTaken = true; Tell(one.Long, true); }
                }
                else if (now - (one.MissingSince ??= now) >= LostMilliseconds) Drop(one);
            }
            else EndOfDouble(one, now);
            if (one.PulseFrom is { } from && now - from >= PulseMilliseconds) EndPulse(one);
        }
    }

    /// <summary>Everything up, and nothing that waits comes any more.</summary>
    public void ReleaseAll() { foreach (var one in _combinations) { Drop(one); EndPulse(one); } }

    /// <summary>A modifier that goes down under a button whose press is already another combination's changes nothing. The
    /// button is the input recorded last; Ctrl, Alt and Shift are modifiers wherever they stand.</summary>
    private bool ButtonTaken(Combination wanted) =>
        _combinations.Any(o => o.By is not null && wanted.First.Extends(o.First) && o.First.Inputs.Any(wanted.First.Button.Same));

    private void Press(Combination one, BindingInput by, long now)
    {
        EndOfDouble(one, now);
        one.By = by; one.PressedAt = now; one.MissingSince = null; one.LongTaken = false;
        (one.Second, one.CanDouble) = (one.CanDouble, false);
        if (one.Second) Tell(one.Double, true); else if (!one.Waits) Tell(one.Normal, true);
    }

    private void Release(Combination one, long now)
    {
        one.By = null; one.ReleasedAt = now;
        if (one.Second) Tell(one.Double, false);
        else if (!one.Waits) Tell(one.Normal, false);
        else if (one.LongTaken) Tell(one.Long, false);
        else if (one.Double.Length > 0) one.CanDouble = true;
        else Pulse(one, now);
    }

    /// <summary>The time for a second press is over: the first was a normal one.</summary>
    private void EndOfDouble(Combination one, long now)
    {
        if (!one.CanDouble || now - one.ReleasedAt <= _timings.DoubleMilliseconds) return;
        one.CanDouble = false; Pulse(one, now);
    }

    private void Drop(Combination one)
    {
        one.CanDouble = false;
        if (one.By is null) return;
        one.By = null;
        if (one.Second) Tell(one.Double, false); else if (!one.Waits) Tell(one.Normal, false); else if (one.LongTaken) Tell(one.Long, false);
    }

    private void Pulse(Combination one, long now)
    {
        if (one.Normal.Length == 0) return;
        EndPulse(one); // two quick presses are two
        one.PulseFrom = now; Tell(one.Normal, true);
    }

    private void EndPulse(Combination one)
    {
        if (one.PulseFrom is null) return;
        one.PulseFrom = null; Tell(one.Normal, false);
    }

    private void Tell(KeyBinding[] bindings, bool down) { foreach (var binding in bindings) changed(binding, down); }
}
