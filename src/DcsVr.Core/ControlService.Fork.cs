namespace DcsVr.Core;

// The official DCS Control on the same PC (docs/FORK.md): both versions write the same files in DCS, each with its own
// record of originals, so this one writes nothing while the official one has changes there.
public sealed partial class ControlService
{
    private string? officialIn;
    /// <summary>The %LOCALAPPDATA% to look for the official version's record in: the real one for the pilot's own state
    /// folder, none for another (--state, a test's). Settable for tests.</summary>
    internal string? OfficialIn
    {
        get => officialIn ?? (StateRoot.Equals(Path.GetFullPath(DefaultStateRoot), StringComparison.OrdinalIgnoreCase)
            ? Environment.GetFolderPath(Environment.SpecialFolder.LocalApplicationData) : null);
        init => officialIn = value;
    }
    private string? OfficialRecord() => OfficialIn is { } local ? Fork.OfficialRecord(local) : null;
    private void RefuseWhileOfficialManagesDcs()
    {
        if (OfficialRecord() is { } record) throw new InvalidOperationException(string.Format(System.Globalization.CultureInfo.InvariantCulture, Fork.OfficialManages, record));
    }

    /// <summary>Back to stock DCS while the official version has changes in DCS: nothing to do when this version has none
    /// (so it can be uninstalled), refused otherwise. Null: the official version has none.</summary>
    private RestoreResult? RestoreBesideOfficial()
    {
        if (OfficialRecord() is null) return null;
        if (Originals.Status() is not { Count: 0, State: "clean" }) RefuseWhileOfficialManagesDcs();
        return new(true, [], Fork.NothingOfOurs);
    }
}
