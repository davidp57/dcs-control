using System.Globalization;

namespace DcsVr.Core;

/// <summary>Head smoothing's settings (docs/HEAD_SMOOTHING.md). Each is written to the profile only when changed, so a
/// profile that never used it is the one earlier versions open.</summary>
public sealed partial record VrProfile
{
    /// <summary>Takes the small tremor out of the head pose, below every other layer. Off by default.</summary>
    [WrittenWhenChanged] public bool HeadSmoothing { get; init; }
    /// <summary>Percent: 100 is the layer's own setting, 200 halves both cutoffs (steadier), 50 doubles them.</summary>
    [WrittenWhenChanged] public int HeadSmoothingStrength { get; init; } = 100;
    /// <summary>The rotation filter at strength 100: its cutoff at rest in Hz, and how much a fast turn opens it.</summary>
    [WrittenWhenChanged] public double HeadSmoothingRotationCutoff { get; init; } = 1;
    [WrittenWhenChanged] public double HeadSmoothingRotationBeta { get; init; } = 2;
    /// <summary>The position is filtered too, with a cutoff and a speed response of its own.</summary>
    [WrittenWhenChanged] public bool HeadSmoothingPosition { get; init; } = true;
    [WrittenWhenChanged] public double HeadSmoothingPositionCutoff { get; init; } = .5;
    [WrittenWhenChanged] public double HeadSmoothingPositionBeta { get; init; } = 20;
    /// <summary>How fast both filters notice a move, in Hz.</summary>
    [WrittenWhenChanged] public double HeadSmoothingSpeedCutoff { get; init; } = 1;
    /// <summary>Turns the smoothing off and on in flight, to compare; read when DCS starts.</summary>
    [WrittenWhenChanged] public string HeadSmoothingToggleKey { get; init; } = HeadSmoothingLayer.DefaultKey;
    /// <summary>The layer is loaded for this launch: VR only.</summary>
    [System.Text.Json.Serialization.JsonIgnore] public bool UsesHeadSmoothing => HeadSmoothing && !Desktop;
}

/// <summary>The head smoothing OpenXR layer (native/head_smoothing): its files, its place in the chain, its checks.</summary>
public static class HeadSmoothingLayer
{
    public const string LayerName = "XR_APILAYER_DCSVR_head_smoothing";
    public const string FolderName = "headsmoothing";
    public const string DllName = LayerName + ".dll";
    public const string IniName = "HeadSmoothing.ini";
    public const string HotkeyVariable = "DCSVR_SMOOTH_HOTKEY";
    /// <summary>Alt+Shift+F9, free in DCS's default bindings and outside the engine optimizations' Ctrl+Alt keys.</summary>
    public const string DefaultKey = "120:6";
    public const int StrengthMin = 25, StrengthMax = 300;
    /// <summary>What the layer itself keeps (native/head_smoothing/settings.hpp).</summary>
    public const double CutoffMin = .05, CutoffMax = 20, RotationBetaMax = 50, PositionBetaMax = 200, SpeedCutoffMin = .1;

    /// <summary>Below everything that must see one and the same head: last, or right above the eye-tracker bridge, which
    /// has to stay next to the runtime.</summary>
    public static int InsertAt(IReadOnlyList<string> layerNames)
    {
        for (var i = 0; i < layerNames.Count; i++)
            if (GazeBridge.IsGazeLayerName(layerNames[i])) return i;
        return layerNames.Count;
    }

    /// <summary>HeadSmoothing.ini. The strength is not a key of the layer: it is in the two cutoffs.</summary>
    public static string Ini(VrProfile p)
    {
        string Cutoff(double atHundred) => N(Math.Clamp(atHundred * 100 / p.HeadSmoothingStrength, CutoffMin, CutoffMax));
        return $"""
            ; Written by DCS Control. Read again in flight within about a second.
            [HeadSmoothing]
            Enabled={(p.UsesHeadSmoothing ? 1 : 0)}
            RotMinCutoff={Cutoff(p.HeadSmoothingRotationCutoff)}
            RotBeta={N(p.HeadSmoothingRotationBeta)}
            PosEnabled={(p.HeadSmoothingPosition ? 1 : 0)}
            PosMinCutoff={Cutoff(p.HeadSmoothingPositionCutoff)}
            PosBeta={N(p.HeadSmoothingPositionBeta)}
            DCutoff={N(p.HeadSmoothingSpeedCutoff)}

            """;
    }
    private static string N(double value) => value.ToString("0.####", CultureInfo.InvariantCulture);

    /// <summary>The shipped DLL, checked against its .sha256 (<paramref name="matches"/>); null when the profile does not load it.</summary>
    internal static string? Locate(VrProfile profile, string distributionRoot, Func<string, bool> matches)
    {
        if (!profile.UsesHeadSmoothing) return null;
        var dll = Path.Combine(distributionRoot, "components", FolderName, DllName);
        return File.Exists(dll) && File.Exists(dll + ".sha256") && matches(dll) ? dll : throw new InvalidDataException("The head smoothing layer is modified or incomplete.");
    }

    /// <summary>The values the layer takes, and a key of its own beside <paramref name="otherKeys"/>, the in-flight keys in use.</summary>
    internal static void Check(VrProfile p, IEnumerable<Hotkey> otherKeys, Action<string, string> error)
    {
        if (!p.UsesHeadSmoothing) return;
        void Range(double value, double min, double max, string code, string what)
        {
            if (!(value >= min && value <= max)) error(code, string.Format(CultureInfo.InvariantCulture, "{0} must be between {1} and {2}.", what, min, max));
        }
        Range(p.HeadSmoothingStrength, StrengthMin, StrengthMax, "smoothing-strength", "Head smoothing strength");
        Range(p.HeadSmoothingRotationCutoff, CutoffMin, CutoffMax, "smoothing-rotation-cutoff", "Head smoothing's Rotation cutoff");
        Range(p.HeadSmoothingRotationBeta, 0, RotationBetaMax, "smoothing-rotation-beta", "Head smoothing's Rotation response");
        Range(p.HeadSmoothingPositionCutoff, CutoffMin, CutoffMax, "smoothing-position-cutoff", "Head smoothing's Position cutoff");
        Range(p.HeadSmoothingPositionBeta, 0, PositionBetaMax, "smoothing-position-beta", "Head smoothing's Position response");
        Range(p.HeadSmoothingSpeedCutoff, SpeedCutoffMin, CutoffMax, "smoothing-speed-cutoff", "Head smoothing's Speed cutoff");
        if (!NeuralHotkeys.TryParse(p.HeadSmoothingToggleKey ?? DefaultKey, out var key) || key.IsOff) return;
        if (p.EngineOptimizations && NeuralHotkeys.EngineModuleKey(key))
            error("smoothing-hotkey", $"{NeuralHotkeys.Label(key)} is reserved by Engine Optimizations (Ctrl+Alt+F8 to F12, Page Up and Page Down). Choose another key.");
        if (otherKeys.Contains(key)) error("hotkey-conflict", "The Head smoothing switch needs a key of its own: another in-flight switch uses it.");
    }
}
