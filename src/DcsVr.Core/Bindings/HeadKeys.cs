using System.Globalization;
using System.IO.MemoryMappedFiles;

namespace DcsVr.Core.Bindings;

/// <summary>Something the head view layer does for a key. <paramref name="Index"/> is its place in the layer's block
/// (native/head_view/dcsvr_head_keys.h).</summary>
public sealed record HeadViewAction(string Id, string Name, int Index)
{
    public const int SnapViews = 16;
    private const int FirstSnapView = 8;
    /// <summary>The number of the snap view it shows, from 1; null for the others.</summary>
    public int? SnapView => Index >= FirstSnapView ? Index - FirstSnapView + 1 : null;
    public static IReadOnlyList<HeadViewAction> All { get; } =
    [
        new("headPivot", "Pivot", 0), new("headSetOrigin", "Set origin", 1), new("headReleaseOrigin", "Release origin", 2), new("headPivotHold", "Hold pivot", 3),
        .. Enumerable.Range(0, SnapViews).Select(i => new HeadViewAction("headSnapView" + Number(i), "Snap view " + Number(i), FirstSnapView + i)),
    ];
    public static HeadViewAction? Find(string id) => All.FirstOrDefault(a => a.Id == id);
    private static string Number(int index) => (index + 1).ToString(CultureInfo.InvariantCulture);
}

/// <summary>Tells the head view layer inside DCS which of its keys are pressed and held, in a block of shared memory for each
/// DCS. The layout and the rules are native/head_view/dcsvr_head_keys.h's. <see cref="Beat"/> says that somebody still reads
/// the devices: when it stops, the layer counts no key as held.</summary>
internal sealed class HeadKeys : IDisposable
{
    internal const uint Magic = 0x4B484344, Version = 1;
    internal const int Actions = 32, Size = 288, VersionAt = 4, SizeAt = 8, WriterPid = 12, Generation = 16, BeatAt = 20, Presses = 32, Held = 160;
    internal const int BeatMilliseconds = 100;

    private readonly MemoryMappedFile _file;
    private readonly MemoryMappedViewAccessor _view;
    private readonly int[] _down = new int[Actions]; // several combinations may hold one action
    private long? _beatAt;

    internal static string NameOf(int pid) => @"Local\DcsVrHeadKeys_v1_" + pid.ToString(CultureInfo.InvariantCulture);

    /// <summary>The block of this DCS, or null when it cannot be used (a DCS started as administrator made it).</summary>
    public static HeadKeys? Open(int pid)
    {
        try { return Of(MemoryMappedFile.CreateOrOpen(NameOf(pid), Size)); }
        catch (Exception e) when (e is IOException or UnauthorizedAccessException) { return null; }
    }

    internal static HeadKeys Of(MemoryMappedFile file)
    {
        try { return new(file, file.CreateViewAccessor(0, Size)); } catch { file.Dispose(); throw; }
    }

    /// <summary>Takes the block: no magic while the rest is written, so that the layer reads nothing half done.</summary>
    private HeadKeys(MemoryMappedFile file, MemoryMappedViewAccessor view)
    {
        _file = file; _view = view;
        _view.Write(0, 0u); Thread.MemoryBarrier();
        for (var action = 0; action < Actions; action++) { _view.Write(Presses + 4 * action, 0u); _view.Write(Held + 4 * action, 0u); }
        _view.Write(WriterPid, (uint)Environment.ProcessId); _view.Write(VersionAt, Version); _view.Write(SizeAt, (uint)Size);
        Add(Generation); Add(BeatAt);
        Thread.MemoryBarrier(); _view.Write(0, Magic);
    }

    /// <summary>A key of this action went down or up.</summary>
    public void Set(HeadViewAction action, bool down)
    {
        ref var held = ref _down[action.Index];
        // One that was down before this DCS started goes up here alone.
        held = Math.Max(0, held + (down ? 1 : -1));
        if (down) Add(Presses + 4 * action.Index);
        _view.Write(Held + 4 * action.Index, held > 0 ? 1u : 0u);
    }

    /// <summary>Called often, from the thread that reads the devices and from no other: if it stands still, so does the beat.</summary>
    public void Beat(long now)
    {
        if (_beatAt is { } last && now - last < BeatMilliseconds) return;
        _beatAt = now; Add(BeatAt);
    }

    private void Add(int at) => _view.Write(at, unchecked(_view.ReadUInt32(at) + 1));

    /// <summary>Nothing stays held.</summary>
    public void Dispose()
    {
        for (var action = 0; action < Actions; action++) _view.Write(Held + 4 * action, 0u);
        _view.Dispose(); _file.Dispose();
    }
}
