using System.Diagnostics;
using DcsVr.Core;

namespace DcsVr.Tests;

/// <summary>The pilot's state is in %LOCALAPPDATA%\DcsControlFork, in the app and in scripts/installer.ps1, whatever the
/// official version has there (DcsControl, and DcsVrControl before its 0.5.0).</summary>
static class StateFolderTests
{
    public static void Register() => Test("The state folder is this version's own, also next to the official version's", () =>
    {
        // What stands in %LOCALAPPDATA% (a name ending in \ is a folder), and the state folder that follows from it.
        var cases = new (string Name, string[] Entries, string Expected)[]
        {
            ("engine", [@"DcsVrControl\draft.json", @"DcsControl\resolve\DCS.exe-1.json"], "DcsControlFork"),
            ("empty", [@"DcsVrControl\draft.json", @"DcsControl\"], "DcsControlFork"),
            ("earlier only", [@"DcsVrControl\draft.json"], "DcsControlFork"),
            ("own state", [@"DcsVrControl\draft.json", @"DcsControl\resolve\DCS.exe-1.json", @"DcsControl\draft.json"], "DcsControlFork"),
            ("own folder", [@"DcsVrControl\draft.json", @"DcsControl\originals\"], "DcsControlFork"),
            ("engine, no earlier", [@"DcsControl\resolve\DCS.exe-1.json"], "DcsControlFork"),
            ("new PC", [], "DcsControlFork"),
        };
        var script = File.ReadAllLines(Path.Combine(workspace, "scripts/installer.ps1"));
        var at = Array.FindIndex(script, l => l.TrimStart().StartsWith("$stateRoot =", StringComparison.Ordinal));
        Require(at >= 0, "installer.ps1 picks the state folder");
        var probe = Make("state-folder/probe.ps1", "$ErrorActionPreference = 'Stop'\n" + script[at] + "\nWrite-Output $stateRoot\n");
        foreach (var (name, entries, expected) in cases)
        {
            var local = Path.GetFullPath(Path.Combine(root, "state-folder", name)); Directory.CreateDirectory(local);
            foreach (var entry in entries)
                if (entry.EndsWith('\\')) Directory.CreateDirectory(Path.Combine(local, entry));
                else { Directory.CreateDirectory(Path.GetDirectoryName(Path.Combine(local, entry))!); File.WriteAllText(Path.Combine(local, entry), "{}"); }
            Require(ControlService.StateRootIn(local) == Path.Combine(local, expected), name + ": the app");
            var start = new ProcessStartInfo(Path.Combine(Environment.SystemDirectory, "WindowsPowerShell", "v1.0", "powershell.exe")) { UseShellExecute = false, CreateNoWindow = true, RedirectStandardOutput = true };
            foreach (var argument in new[] { "-NoProfile", "-NonInteractive", "-ExecutionPolicy", "Bypass", "-File", probe }) start.ArgumentList.Add(argument);
            start.Environment["LOCALAPPDATA"] = local;
            using var process = Process.Start(start)!; var said = process.StandardOutput.ReadToEnd().Trim(); process.WaitForExit();
            Require(said == Path.Combine(local, expected), name + ": installer.ps1 says " + said);
        }
    });
}
