namespace DcsVr.Core.Bindings;

/// <summary>Which combinations a press completes.</summary>
public static class BindingMatcher
{
    /// <summary>The combinations <paramref name="change"/> completes: it is one of their inputs and all the others are held.
    /// One that has keys also wants exactly its Ctrl, Alt and Shift. When one completed combination holds all of another
    /// (button 5 + button 3, and button 3 alone), only the longer one counts.</summary>
    /// <param name="altGr">AltGr is held, which also works a combination with both Ctrl and Alt (dcsvr_keys.h, Match).</param>
    public static IReadOnlyList<KeyBinding> Completed(IEnumerable<KeyBinding> bindings, InputChange change, Func<int, bool> keyHeld,
        IReadOnlyCollection<BindingInput> heldOnDevices, IReadOnlyCollection<InputDevice> devices, bool altGr = false)
    {
        if (!change.Down) return [];
        var completed = bindings.Where(b => Completes(b, change.Input, altGr && (b.Modifiers & 3) == 3 ? key => key == BindingKeys.Control || keyHeld(key) : keyHeld, heldOnDevices, devices)).ToArray();
        return completed.Length < 2 ? completed : [.. completed.Where(b => !completed.Any(longer => longer.Extends(b)))];
    }

    /// <summary>What was held at a change, when a look at the devices found several: those that went down after it are not yet.
    /// Else two buttons pressed at once would complete their combination twice.</summary>
    internal static IReadOnlyCollection<BindingInput> HeldAt(IReadOnlyCollection<BindingInput> held, IReadOnlyCollection<BindingInput> later) =>
        later.Count == 0 ? held : [.. held.Where(h => !later.Any(h.Same))];

    private static bool Completes(KeyBinding binding, BindingInput pressed, Func<int, bool> keyHeld,
        IReadOnlyCollection<BindingInput> heldOnDevices, IReadOnlyCollection<InputDevice> devices)
    {
        var last = binding.Inputs.FirstOrDefault(i => Is(i, pressed, devices));
        if (last is null) return false;
        foreach (var input in binding.Inputs)
            if (!ReferenceEquals(input, last) && !(input.Key is { } key ? keyHeld(key) : heldOnDevices.Any(h => Is(input, h, devices)))) return false;
        return !binding.Inputs.Any(i => i.IsKey)
            || BindingKeys.Modifiers.All(m => keyHeld(m.Key) == ((binding.Modifiers & m.Bit) != 0));
    }

    /// <summary>The same combinations with the GUID each device has now, so that two of them on one button are seen as such
    /// whenever they were recorded. The very same list when nothing changes. Not where two connected devices have the name:
    /// <see cref="Is"/> takes either.</summary>
    public static IReadOnlyList<KeyBinding> OnConnected(IReadOnlyList<KeyBinding> bindings, IReadOnlyCollection<InputDevice> devices)
    {
        BindingInput Now(BindingInput input) => input.IsKey || string.IsNullOrEmpty(input.DeviceName) || devices.Any(d => string.Equals(d.Guid, input.DeviceGuid, StringComparison.OrdinalIgnoreCase))
            || devices.Where(d => d.Name == input.DeviceName).ToArray() is not [var only] ? input : input with { DeviceGuid = only.Guid };
        KeyBinding[] next = [.. bindings.Select(b => b.Inputs.Select(Now).ToArray() is var inputs && inputs.SequenceEqual(b.Inputs) ? b : b with { Inputs = inputs })];
        return next.SequenceEqual(bindings, ReferenceEqualityComparer.Instance) ? bindings : next;
    }

    /// <summary>A device is known by its GUID. By its name only when no connected device has that GUID any more: Windows
    /// may give a new one when the USB port changes.</summary>
    internal static bool Is(BindingInput wanted, BindingInput input, IReadOnlyCollection<InputDevice> devices)
    {
        if (wanted.IsKey || input.IsKey) return wanted.Key == input.Key;
        if (!wanted.SameControl(input)) return false;
        if (string.Equals(wanted.DeviceGuid, input.DeviceGuid, StringComparison.OrdinalIgnoreCase)) return true;
        return !devices.Any(d => string.Equals(d.Guid, wanted.DeviceGuid, StringComparison.OrdinalIgnoreCase))
            && !string.IsNullOrEmpty(wanted.DeviceName) && wanted.DeviceName == input.DeviceName;
    }
}

/// <summary>Records a combination by pressing it: what goes down is added, and the first of those let go ends it. Esc
/// alone cancels. What was already held at the start does not count.</summary>
/// <param name="most">How many it takes; more that go down are left out.</param>
public sealed class BindingCapture(int most = KeyBinding.MaxInputs)
{
    private readonly List<BindingInput> _inputs = [];
    public IReadOnlyList<BindingInput> Inputs => _inputs;
    public bool Done { get; private set; }
    public bool Cancelled { get; private set; }

    /// <summary>True when the combination changed or ended.</summary>
    public bool Apply(InputChange change)
    {
        if (Done || Cancelled) return false;
        var known = _inputs.Any(change.Input.Same);
        if (!change.Down) return known && (Done = true);
        if (change.AltGr) _inputs.RemoveAll(i => i.Key == BindingKeys.Control);
        if (_inputs.Count == 0 && change.Input.Key == 0x1B) return Cancelled = true;
        if (known || _inputs.Count >= most) return false;
        _inputs.Add(change.Input);
        return true;
    }
}
