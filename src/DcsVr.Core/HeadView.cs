using System.Collections;
using System.Globalization;
using System.Text;
using DcsVr.Core.Bindings;

namespace DcsVr.Core;

/// <summary>The pivot's settings and the snap views (docs/HEAD_VIEW.md). Each is written to the profile only when changed, so
/// a profile that never used them is the one earlier versions open. Their keys are this PC's (<see cref="BindingsFile.HeadView"/>).</summary>
public sealed partial record VrProfile
{
    /// <summary>Past a deadzone the view turns further than the head. Off by default.</summary>
    [WrittenWhenChanged] public bool Pivot { get; init; }
    /// <summary>On as soon as DCS starts; else its key turns it on.</summary>
    [WrittenWhenChanged] public bool PivotAtStart { get; init; }
    [WrittenWhenChanged] public double PivotYawMultiplier { get; init; } = 1.5;
    [WrittenWhenChanged] public double PivotYawDeadzone { get; init; } = 8;
    /// <summary>The degrees added at most; 0 is no limit.</summary>
    [WrittenWhenChanged] public double PivotYawMaxExtra { get; init; } = 120;
    [WrittenWhenChanged] public double PivotPitchMultiplier { get; init; } = 1.5;
    [WrittenWhenChanged] public double PivotPitchDeadzone { get; init; } = 8;
    [WrittenWhenChanged] public double PivotPitchMaxExtra { get; init; } = 120;
    [WrittenWhenChanged] public double PivotRampSeconds { get; init; } = .35;
    [WrittenWhenChanged] public double PivotSmoothing { get; init; } = .2;
    /// <summary>The pivot goes on while a snap view is shown.</summary>
    [WrittenWhenChanged] public bool PivotInSnapViews { get; init; }
    /// <summary>The snap views below can be used. Off by default; the list stays while it is off.</summary>
    [WrittenWhenChanged] public bool SnapViews { get; init; }
    [WrittenWhenChanged] public IReadOnlyList<SnapView> SnapViewList { get => _snapViewList; init => _snapViewList = new(value); }
    private readonly SnapViewList _snapViewList = new([]);
    /// <summary>The head view layer is loaded for this launch: VR only, and only with something for it to do.</summary>
    [System.Text.Json.Serialization.JsonIgnore] public bool UsesHeadView => !Desktop && (Pivot || SnapViews && SnapViewList.Count > 0);
}

/// <summary>One snap view. <paramref name="Slot"/> (1 to 16) is its number in the layer and ties it to its key, so a view
/// keeps its key when another one is deleted.</summary>
/// <param name="Label">The pilot's name for it. Not "name", which the page leaves out when it compares two profiles.</param>
/// <param name="Yaw">Degrees from ahead, positive to the right.</param>
/// <param name="Pitch">Degrees, positive upwards.</param>
/// <param name="Hold">Shown while its key is held; else one press shows it and the next one ends it.</param>
public sealed record SnapView(int Slot, string Label = "", double Yaw = 0, double Pitch = 0, double RightCm = 0, double UpCm = 0, double ForwardCm = 0,
    double TransitionSeconds = .18, bool Hold = false);

/// <summary>The snap views of a profile, compared one by one, so profiles with equal views are equal records.</summary>
public sealed class SnapViewList(IEnumerable<SnapView?>? views) : IReadOnlyList<SnapView>, IEquatable<SnapViewList>
{
    private readonly SnapView[] _views = views?.OfType<SnapView>().ToArray() ?? [];
    public SnapView this[int index] => _views[index];
    public int Count => _views.Length;
    public IEnumerator<SnapView> GetEnumerator() => ((IEnumerable<SnapView>)_views).GetEnumerator();
    IEnumerator IEnumerable.GetEnumerator() => GetEnumerator();
    public bool Equals(SnapViewList? other) => other is not null && _views.SequenceEqual(other._views);
    public override bool Equals(object? obj) => obj is SnapViewList other && Equals(other);
    public override int GetHashCode() { var hash = new HashCode(); foreach (var view in _views) hash.Add(view); return hash.ToHashCode(); }
}

/// <summary>The head view OpenXR layer (native/head_view): its files, its place in the chain, its checks, its keys.</summary>
public static class HeadViewLayer
{
    public const string LayerName = "XR_APILAYER_DCSVR_head_view";
    public const string FolderName = "headview";
    public const string DllName = LayerName + ".dll";
    public const string IniName = "HeadView.ini";
    public const string LicenseName = "LICENSE-VectorXR.txt";
    public const int LabelMax = 40;

    /// <summary>Where VectorXR's head rotation goes, which does the same job: below Quad Views and the other add-ons, which
    /// then draw for the turned head, and above OFXR, head smoothing and the eye-tracker bridge, which get the real one.</summary>
    public static int InsertAt(IReadOnlyList<string> layerNames) => VectorXr.InsertAt(layerNames);

    /// <summary>HeadView.ini. A section [SnapViewN] makes the view exist, so one that is off has none.</summary>
    public static string Ini(VrProfile p)
    {
        var text = new StringBuilder($"""
            ; Written by DCS Control. Read again in flight within about a second.
            [Pivot]
            Enabled={Flag(p.Pivot && !p.Desktop)}
            ActiveAtStart={Flag(p.PivotAtStart)}
            YawMultiplier={N(p.PivotYawMultiplier)}
            YawDeadzone={N(p.PivotYawDeadzone)}
            YawMaxExtra={N(p.PivotYawMaxExtra)}
            PitchMultiplier={N(p.PivotPitchMultiplier)}
            PitchDeadzone={N(p.PivotPitchDeadzone)}
            PitchMaxExtra={N(p.PivotPitchMaxExtra)}
            RampSeconds={N(p.PivotRampSeconds)}
            Smoothing={N(p.PivotSmoothing)}
            ApplyToSnapViews={Flag(p.PivotInSnapViews)}

            """);
        foreach (var view in p.SnapViews && !p.Desktop ? p.SnapViewList.OrderBy(v => v.Slot) : Enumerable.Empty<SnapView>())
            text.Append(CultureInfo.InvariantCulture, $"""

                [SnapView{view.Slot}]
                Name={view.Label}
                Yaw={N(view.Yaw)}
                Pitch={N(view.Pitch)}
                RightCm={N(view.RightCm)}
                UpCm={N(view.UpCm)}
                ForwardCm={N(view.ForwardCm)}
                TransitionSeconds={N(view.TransitionSeconds)}
                Hold={Flag(view.Hold)}

                """);
        return text.ToString();
    }
    private static string N(double value) => value.ToString("0.####", CultureInfo.InvariantCulture);
    private static int Flag(bool on) => on ? 1 : 0;

    /// <summary>The head view keys <paramref name="profile"/> uses: those of its own snap views, and the pivot's and the
    /// origin's while the layer runs. What another profile's view has on this PC does nothing here.</summary>
    public static IReadOnlyList<KeyBinding> ActiveKeys(BindingsFile file, VrProfile profile) => !profile.ForLaunch().UsesHeadView ? [] :
        [.. (file.HeadView ?? []).Where(b => HeadViewAction.Find(b.Action) is { } action
            && (action.SnapView is not { } slot || profile.SnapViews && profile.SnapViewList.Any(v => v.Slot == slot)))];

    /// <summary>The shipped DLL, checked against its .sha256 (<paramref name="matches"/>); null when the profile does not load it.</summary>
    internal static string? Locate(VrProfile profile, string distributionRoot, Func<string, bool> matches)
    {
        if (!profile.UsesHeadView) return null;
        var dll = Path.Combine(distributionRoot, "components", FolderName, DllName);
        return File.Exists(dll) && File.Exists(dll + ".sha256") && matches(dll) ? dll : throw new InvalidDataException("The head view layer is modified or incomplete.");
    }

    /// <summary>The values the layer takes, one function that turns the head, and what was never flown together.</summary>
    internal static void Check(VrProfile p, Action<string, string> error, Action<string, string> warning)
    {
        if (!p.UsesHeadView) return;
        if (p.KeepsVectorXr)
            error("head-view-vectorxr", $"{(p.Pivot ? "Pivot" : "Snap views")} and Keep VectorXR head rotation both turn your view, and only one may. Turn off Keep VectorXR head rotation (VR add-ons), or Pivot and Snap views (View and head).");
        if (p.UsesHeadTurnCompensation)
            warning("head-view-edges", "Pivot and snap views have never been flown with Fast head-turn compensation. If the picture is wrong in a turn, turn that one off.");
        void Range(double value, double min, double max, string code, string what)
        {
            if (!(value >= min && value <= max)) error(code, string.Format(CultureInfo.InvariantCulture, "{0} must be between {1} and {2}.", what, min, max));
        }
        if (p.Pivot)
        {
            Range(p.PivotYawMultiplier, 1, 3, "pivot-yaw-multiplier", "Pivot's Sideways multiplier");
            Range(p.PivotYawDeadzone, 0, 180, "pivot-yaw-deadzone", "Pivot's Sideways deadzone");
            Range(p.PivotYawMaxExtra, 0, 180, "pivot-yaw-max", "Pivot's Most added sideways");
            Range(p.PivotPitchMultiplier, 1, 3, "pivot-pitch-multiplier", "Pivot's Up and down multiplier");
            Range(p.PivotPitchDeadzone, 0, 90, "pivot-pitch-deadzone", "Pivot's Up and down deadzone");
            Range(p.PivotPitchMaxExtra, 0, 180, "pivot-pitch-max", "Pivot's Most added up and down");
            Range(p.PivotRampSeconds, 0, 2, "pivot-ramp", "Pivot's Fade time");
            Range(p.PivotSmoothing, 0, 1, "pivot-smoothing", "Pivot's Smoothing");
        }
        if (!p.SnapViews) return;
        if (p.SnapViewList.Any(v => v.Slot is < 1 or > HeadViewAction.SnapViews) || p.SnapViewList.Select(v => v.Slot).Distinct().Count() != p.SnapViewList.Count)
            error("snap-view-slots", $"Each snap view needs a number of its own from 1 to {HeadViewAction.SnapViews}. Delete the one that was added last.");
        foreach (var view in p.SnapViewList)
        {
            var what = string.IsNullOrWhiteSpace(view.Label) ? "Snap view " + view.Slot.ToString(CultureInfo.InvariantCulture) : "Snap view " + view.Label.ReplaceLineEndings(" ");
            if (view.Label is null || view.Label.Length > LabelMax || view.Label.Any(char.IsControl))
                error("snap-view-name", $"A snap view's name has at most {LabelMax} letters, on one line.");
            Range(view.Yaw, -180, 180, "snap-view-yaw", what + ": Sideways");
            Range(view.Pitch, -85, 85, "snap-view-pitch", what + ": Up and down");
            Range(view.RightCm, -100, 100, "snap-view-right", what + ": Move right");
            Range(view.UpCm, -100, 100, "snap-view-up", what + ": Move up");
            Range(view.ForwardCm, -100, 100, "snap-view-forward", what + ": Move forward");
            Range(view.TransitionSeconds, 0, 2, "snap-view-transition", what + ": Time to get there");
        }
    }

    /// <summary>The Checks entry for the other program that turns the view: VectorXR is refused or off, XRNeckSafer is not.</summary>
    public static IEnumerable<ReadinessCheck> Checks(VrProfile profile, InventorySnapshot inventory)
    {
        if (profile.UsesHeadView && !profile.KeepsVectorXr && VectorXr.NeckSaferOn(profile, inventory))
            yield return new("head-view-necksafer", CheckState.Warning, "Head rotation", "XRNeckSafer is on too. It turns your view as Pivot and Snap views do, and the turns add up: turn one of them off.");
    }
}
