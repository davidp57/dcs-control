using System.Text.Json;

namespace DcsVr.Core;

/// <summary>
/// What sets this modified version apart from the official DCS Control, in one place: its name, its folders, its entry in
/// Windows, and the rules for two versions on one PC (docs/FORK.md). The official version's folders are only ever read.
/// native/setup/setup.cpp and scripts/installer.ps1 hold the same names (ForkTests compares them).
/// </summary>
public static class Fork
{
    /// <summary>The folder name below %LOCALAPPDATA% and %LOCALAPPDATA%\Programs, and the Settings > Apps key.</summary>
    public const string Id = "DcsControlFork";
    public const string DisplayName = "DCS Control (fork)";
    /// <summary>The same three names of the official version, and the window title it has.</summary>
    public const string OfficialId = "DcsControl", OfficialTitle = "DCS Control";
    private const string UninstallKeys = @"Software\Microsoft\Windows\CurrentVersion\Uninstall\";
    public const string UninstallKey = UninstallKeys + Id;

    public const string NoUpdates = "This modified version does not look for updates: the official release would replace it. Install a new version of it by hand.";
    public const string NoGoingBack = "This modified version cannot go back by itself. To go back, install an earlier setup of it.";
    public const string OfficialManages = "The official DCS Control has changed DCS (its record is in {0}). Only one of the two may do that at a time, so nothing was written. Open the official DCS Control, press Back to stock DCS under Help, close it, then try again here.";
    public const string NothingOfOurs = "this version has nothing to put back; the official DCS Control's changes are still in DCS";

    private static string LocalAppData => Environment.GetFolderPath(Environment.SpecialFolder.LocalApplicationData);

    /// <summary>Where Settings > Apps says the official version is; null when it is not installed. Settable for tests.</summary>
    internal static Func<string?> OfficialLocation { get; set; } = () =>
    {
        try
        {
            using var key = Microsoft.Win32.Registry.CurrentUser.OpenSubKey(UninstallKeys + OfficialId);
            return key?.GetValue("InstallLocation") as string;
        }
        catch (Exception e) when (e is System.Security.SecurityException or IOException or UnauthorizedAccessException) { return null; }
    };

    /// <summary>Refuses to install into, or uninstall from, the official version's folder.</summary>
    internal static void RefuseOfficialFolder(string root)
    {
        foreach (var folder in new[] { Path.Combine(LocalAppData, "Programs", OfficialId), OfficialLocation() })
            if (!string.IsNullOrWhiteSpace(folder) && Path.IsPathFullyQualified(folder)
                && Path.TrimEndingDirectorySeparator(Path.GetFullPath(folder)).Equals(root, StringComparison.OrdinalIgnoreCase))
                throw new InvalidOperationException("This folder belongs to the official DCS Control: " + root + ". Choose another folder for this modified version.");
    }

    /// <summary>The state folder the official version uses, by its own rule: DcsVrControl (its name before 0.5.0) only while
    /// DcsControl holds nothing but the engine module's resolve folder. The other one is a leftover it never changes again.</summary>
    private static string OfficialState(string localAppData)
    {
        var current = Path.Combine(localAppData, OfficialId); var earlier = Path.Combine(localAppData, ControlService.LegacyStateFolder);
        return Directory.Exists(earlier) && !HoldsState(current) ? earlier : current;
    }

    private static bool HoldsState(string folder)
    {
        try { return Directory.Exists(folder) && Directory.EnumerateFileSystemEntries(folder).Any(e => !Path.GetFileName(e).Equals("resolve", StringComparison.OrdinalIgnoreCase)); }
        catch (Exception e) when (e is IOException or UnauthorizedAccessException) { return true; }
    }

    /// <summary>The official version's record of originals when it says that files in DCS are changed now; null when DCS is
    /// free. Read only, with no lock and no conversion. A record that cannot be read counts as changed: writing over
    /// unknown changes would take the official version's files for DCS's own.</summary>
    public static string? OfficialRecord(string localAppData)
    {
        var state = OfficialState(localAppData); var originals = Path.Combine(state, "originals"); var transactions = Path.Combine(state, "transactions");
        return HasChanges(originals) ? originals : !File.Exists(Path.Combine(originals, "baseline.json")) && HasOpenJournal(transactions) ? transactions : null;
    }

    private static bool HasChanges(string originals)
    {
        // The previous copy counts only when the record itself is missing, as OriginalsStore reads them.
        var record = new[] { "baseline.json", "baseline.json.prev" }.Select(name => Path.Combine(originals, name)).FirstOrDefault(File.Exists);
        return record is not null && Says(record, root => root.GetProperty("files").GetArrayLength() > 0
            // "clean" with files left: originals kept for a DCS folder that is gone. DCS itself is back to stock.
            && root.GetProperty("state").GetString() != "clean");
    }

    /// <summary>Versions before the record of originals kept one journal for each apply.</summary>
    private static bool HasOpenJournal(string transactions)
    {
        try
        {
            return Directory.Exists(transactions) && Directory.EnumerateDirectories(transactions).Select(folder => Path.Combine(folder, "journal.json")).Where(File.Exists)
                .Any(journal => Says(journal, root => root.GetProperty("status").GetString() != "restored"));
        }
        catch (Exception e) when (e is IOException or UnauthorizedAccessException) { return true; }
    }

    private static bool Says(string path, Func<JsonElement, bool> changed)
    {
        try { using var document = JsonDocument.Parse(File.ReadAllText(path)); return changed(document.RootElement); }
        catch (Exception e) when (e is IOException or UnauthorizedAccessException or JsonException or KeyNotFoundException or InvalidOperationException) { return true; }
    }

    /// <summary>What is copied from the official version: the settings on screen, the presets, the pilot's own HRTF sets and
    /// DLSS 5 runtime. Never the record of originals, the applied profile or logs: those describe what that version did.</summary>
    private static readonly string[] Importable = ["draft.json", "settings.json", "migrations.json", "presets", "hrtf", "runtimes"];
    private const string ImportAnswer = "official-settings.txt", Retry = "Copy failed.", ReplacedByImport = "before-official-settings";

    /// <summary>The official version's state folder when its settings can be offered: there is something to copy, and this
    /// version never ran here and was not asked before, or the copy failed last time.</summary>
    public static string? SettingsToOffer(string stateRoot, string localAppData)
    {
        var answer = Path.Combine(stateRoot, ImportAnswer);
        if (File.Exists(answer) ? !File.ReadAllText(answer).StartsWith(Retry, StringComparison.Ordinal)
            : new[] { "draft.json", "settings.json" }.Any(name => File.Exists(Path.Combine(stateRoot, name)))
                || Directory.Exists(Path.Combine(stateRoot, "presets")) || HoldsOriginals(Path.Combine(stateRoot, "originals"))) return null;
        var state = OfficialState(localAppData);
        return File.Exists(Path.Combine(state, "draft.json")) || Directory.Exists(Path.Combine(state, "presets")) ? state : null;
    }

    /// <summary>Whether a record of originals was ever written there. Looking at it, as the command line does, only leaves its lock.</summary>
    private static bool HoldsOriginals(string folder) =>
        Directory.Exists(folder) && Directory.EnumerateFileSystemEntries(folder).Any(e => !Path.GetFileName(e).Equals("originals.lock", StringComparison.OrdinalIgnoreCase));

    /// <summary>Writes down that the pilot does not want the copy, so the question comes once.</summary>
    public static void DeclineSettings(string stateRoot) => AtomicFile.WriteText(Path.Combine(stateRoot, ImportAnswer), "Not copied.\n");

    /// <summary>Copies the official version's settings. Everything is copied beside the settings first and then takes their
    /// place, so a file that cannot be copied changes nothing; the exception is thrown and the copy is offered again. What
    /// this version had under the same names is kept in before-official-settings.</summary>
    public static void ImportSettings(string official, string stateRoot)
    {
        var staging = Path.Combine(stateRoot, "official-settings.copying"); var replaced = Path.Combine(stateRoot, ReplacedByImport);
        var moved = new List<(string From, string To)>();
        try
        {
            if (Directory.Exists(staging)) Directory.Delete(staging, true);
            Directory.CreateDirectory(staging); Directory.CreateDirectory(replaced);
            foreach (var name in Importable)
            {
                var source = Path.Combine(official, name);
                if (File.Exists(source)) File.Copy(source, Path.Combine(staging, name));
                else if (Directory.Exists(source))
                    foreach (var file in Directory.EnumerateFiles(source, "*", SearchOption.AllDirectories))
                    {
                        var target = Path.Combine(staging, name, Path.GetRelativePath(source, file));
                        Directory.CreateDirectory(Path.GetDirectoryName(target)!); File.Copy(file, target);
                    }
            }
            foreach (var copy in Directory.GetFileSystemEntries(staging))
            {
                var target = Path.Combine(stateRoot, Path.GetFileName(copy));
                if (Path.Exists(target)) Move(target, Path.Combine(replaced, Path.GetFileName(copy)));
                Move(copy, target);
            }
            Directory.Delete(staging);
            if (Directory.GetFileSystemEntries(replaced).Length == 0) Directory.Delete(replaced);
            AtomicFile.WriteText(Path.Combine(stateRoot, ImportAnswer), "Copied from " + official + ".\n");
        }
        catch (Exception e) when (e is IOException or UnauthorizedAccessException)
        {
            try
            {
                foreach (var (from, to) in moved.AsEnumerable().Reverse()) Directory.Move(to, from);
                if (Directory.Exists(staging)) Directory.Delete(staging, true);
                if (Directory.Exists(replaced)) Directory.Delete(replaced);
                AtomicFile.WriteText(Path.Combine(stateRoot, ImportAnswer), Retry + "\n");
            }
            catch (Exception again) when (again is IOException or UnauthorizedAccessException) { }
            throw;
        }
        // Directory.Move moves a file as well.
        void Move(string from, string to) { Directory.Move(from, to); moved.Add((from, to)); }
    }
}
