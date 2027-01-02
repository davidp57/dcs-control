using System.Collections.Concurrent;
using System.ComponentModel;
using System.Diagnostics;
using System.Globalization;
using System.Runtime.InteropServices;

namespace DcsVr.Core.Bindings;

/// <summary>The <c>DcsVr.Cli bindings</c> process: it presses the in-flight keys while DCS runs, inside DCS where the
/// module takes them (<see cref="FlightKeys"/>), else as bridge keys. Every launch starts it when
/// the applied profile uses a combination, it follows DCS through its own restart, and it ends with DCS. In its own
/// process, as CPU Boost's helper, so that closing the app does not end it.</summary>
public static class BindingsRuntime
{
    public const string Command = "bindings";
    // Per session, as the boost helper's.
    private const string MutexName = @"Local\DcsControl.Bindings", StandDownName = @"Local\DcsControl.Bindings.StandDown";
    /// <summary>How long a DCS that ended is given to start again (its launcher's Play, the Steam edition's restart).</summary>
    internal static TimeSpan RestartGrace { get; set; } = TimeSpan.FromSeconds(30);
    private static readonly TimeSpan FileCheck = TimeSpan.FromSeconds(2), HandoverWait = TimeSpan.FromSeconds(10);

    public static string LogPath(string stateRoot) => Path.Combine(BindingsFile.FolderIn(stateRoot), "reader.log");

    /// <summary>The command for this launch, or null when the profile uses no combination or the CLI is missing. Starts
    /// nothing.</summary>
    /// <exception cref="InvalidDataException">The combinations cannot be read.</exception>
    public static ProcessStartInfo? BuildStart(string stateRoot, VrProfile profile, int dcsPid, string? executable, string? cliDirectory = null)
    {
        var file = BindingsFile.LoadApplied(stateRoot);
        if (file.ActiveIn(profile).Count == 0 && HeadViewLayer.ActiveKeys(file, profile).Count == 0) return null;
        var directory = cliDirectory ?? AppContext.BaseDirectory;
        var cli = new[] { "DcsVr.Cli.exe", "DcsVr.Cli" }.Select(name => Path.Combine(directory, name)).FirstOrDefault(File.Exists);
        if (cli is null) return null;
        var start = new ProcessStartInfo(cli) { WorkingDirectory = Path.GetDirectoryName(cli)!, UseShellExecute = false, CreateNoWindow = true };
        foreach (var argument in new[] { Command, "--state", stateRoot, "--dcs-pid", dcsPid.ToString(CultureInfo.InvariantCulture) }) start.ArgumentList.Add(argument);
        if (executable is not null) { start.ArgumentList.Add("--dcs-exe"); start.ArgumentList.Add(executable); }
        return start;
    }

    /// <summary>Asked before every launch: the reader of the flight before, still waiting for DCS to restart itself, ends
    /// instead of following the new DCS.</summary>
    public static void RequestStandDown()
    {
        try { if (EventWaitHandle.TryOpenExisting(StandDownName, out var standDown)) using (standDown) standDown.Set(); }
        catch (Exception e) when (e is UnauthorizedAccessException or IOException or WaitHandleCannotBeOpenedException) { }
    }

    /// <summary>The next DCS to follow: the one from <paramref name="executable"/> (any without it), never a dedicated
    /// server nor the one that ended.</summary>
    internal static int? Follow(IReadOnlyList<DcsCandidate> candidates, int endedPid, string? executable) => candidates
        .Where(c => c.Pid != endedPid && !c.Server && (executable is null || string.Equals(c.ImagePath, executable, StringComparison.OrdinalIgnoreCase)))
        .OrderByDescending(c => c.StartTime).Select(c => (int?)c.Pid).FirstOrDefault();

    /// <summary>CLI entry point. Returns a process exit code.</summary>
    public static int Run(IReadOnlyList<string> args, TextWriter output, TextWriter error)
    {
        string? Option(string name) { for (var i = 0; i + 1 < args.Count; i++) if (args[i] == name) return args[i + 1]; return null; }
        if (!int.TryParse(Option("--dcs-pid"), NumberStyles.None, CultureInfo.InvariantCulture, out var pid) || pid == 0)
        { error.WriteLine($"Usage: {Command} --dcs-pid PID [--dcs-exe PATH] [--state FOLDER]. Launch DCS starts it."); return 1; }
        var stateRoot = Path.GetFullPath(Option("--state") ?? ControlService.DefaultStateRoot);
        var executable = Option("--dcs-exe") is { Length: > 0 } path ? SystemPaths.Canonical(path) : null;
        using var mutex = new Mutex(initiallyOwned: false, MutexName, out _);
        bool held; try { held = mutex.WaitOne(HandoverWait); } catch (AbandonedMutexException) { held = true; }
        if (!held) { error.WriteLine("The combinations are already being read."); return 0; }
        AppliedProfile? Applied() => new ControlService(AppContext.BaseDirectory, stateRoot).ReadAppliedProfile();
        try { return Read(stateRoot, pid, executable, () => Applied()?.Profile, output, sound => BindingSoundPlayer.Play(stateRoot, sound)); }
        finally { mutex.ReleaseMutex(); }
    }

    internal static int Read(string stateRoot, int pid, string? executable, Func<VrProfile?> applied, TextWriter output, Func<string, bool>? play = null)
    {
        Directory.CreateDirectory(BindingsFile.FolderIn(stateRoot));
        // One flight per file: how a flight went is asked right after it.
        var logPath = LogPath(stateRoot); var logging = new Lock();
        try { File.Delete(logPath); } catch (Exception e) when (e is IOException or UnauthorizedAccessException) { }
        void Log(string line)
        {
            lock (logging)
            {
                output.WriteLine(line);
                try { File.AppendAllText(logPath, DateTime.Now.ToString("yyyy-MM-dd HH:mm:ss.fff  ", CultureInfo.InvariantCulture) + line + Environment.NewLine); }
                catch (Exception e) when (e is IOException or UnauthorizedAccessException) { }
            }
        }

        // Its log can hold what was pressed only as the combinations' names: never another key.
        IReadOnlyList<KeyBinding> bindings = []; var timings = new PressTimings();
        static string NameOf(KeyBinding binding) => BridgeAction.Find(binding.Action)?.Name ?? HeadViewAction.Find(binding.Action)!.Name;
        // Told of every change on the reader's thread; other combinations come from this one.
        PressTracker? tracker = null; var tracking = new Lock(); IReadOnlyList<InputDevice> connected = [];
        DateTime written = default;
        void Reload()
        {
            var file = BindingsFile.AppliedFileIn(stateRoot); var now = File.GetLastWriteTimeUtc(file); if (now == written) return;
            written = now;
            try
            {
                if (applied() is not { } profile) { Log("The applied profile cannot be read."); return; }
                var all = BindingsFile.Load(file);
                bindings = [.. all.ActiveIn(profile), .. HeadViewLayer.ActiveKeys(all, profile)]; timings = all.Timings;
                lock (tracking) tracker?.Set(BindingMatcher.OnConnected(bindings, connected), timings);
                foreach (var binding in bindings) Log($"  {NameOf(binding)}: {binding} -> {(HeadViewAction.Find(binding.Action) is null ? binding.Bridge.ToString() : "head view")}");
                if (bindings.Count == 0) Log("  The applied profile uses no combination.");
                else if (bindings.Any(b => b.Press != PressKind.Normal)) Log($"  A long press takes {timings.LongMilliseconds} ms, a double press at most {timings.DoubleMilliseconds} ms between its two.");
            }
            catch (Exception e) when (e is IOException or InvalidDataException or UnauthorizedAccessException) { Log("The combinations cannot be read: " + e.Message); }
        }
        Log($"Reader started for DCS PID {pid}.");
        Reload();

        using var stopping = new ManualResetEvent(false); using var finished = new ManualResetEvent(false);
        using var standDown = new EventWaitHandle(false, EventResetMode.AutoReset, StandDownName);
        using var reader = new InputReader(); using var sender = new BridgeKeySender(reader.KeyHeld);
        using var presses = new BlockingCollection<KeyBinding>(8);
        // Of the DCS being followed. Opened before the first press, so that it is there however late a module looks.
        FlightKeys? inside = null; var insideLock = new Lock(); var inFlight = 0;
        // A lock of its own: a press inside DCS can keep the other one for a second.
        HeadKeys? head = null; var headLock = new Lock();
        void Attach(int? dcs)
        {
            Volatile.Write(ref inFlight, dcs ?? 0);
            lock (insideLock) { inside?.Dispose(); inside = dcs is { } id ? FlightKeys.Open(id) : null; }
            bool refused; lock (headLock) { head?.Dispose(); head = dcs is { } id ? HeadKeys.Open(id) : null; refused = dcs is not null && head is null; }
            if (refused && bindings.Any(b => HeadViewAction.Find(b.Action) is not null)) Log("The head view keys cannot be handed to this DCS.");
        }
        // Never the name of the pilot's own sound file: this log goes into diagnostic packages.
        using var sounds = new SoundFeedback(action => { lock (insideLock) return inside?.SwitchOf(action); }, (binding, state) => Log($"  {BridgeAction.Find(binding.Action)!.Name} is now: {state.Name}"),
            sound => { if (play?.Invoke(sound) == false) Log("  Its sound could not be played."); });
        reader.DevicesListed += devices => Log("Controllers: " + (devices.Count == 0 ? "none" : string.Join(", ", devices.Select(d => $"{d.Name} ({d.Buttons} buttons, {d.Hats} hats)"))));
        tracker = new((binding, down) =>
        {
            if (HeadViewAction.Find(binding.Action) is { } action) lock (headLock) head?.Set(action, down);
            if (down) presses.TryAdd(binding); // one of the head view only for the log, which this thread never waits for
        });
        lock (tracking) tracker.Set(bindings, timings);
        reader.DevicesListed += devices =>
        {
            lock (tracking)
            {
                connected = devices; var now = BindingMatcher.OnConnected(tracker.Bindings, devices);
                if (!ReferenceEquals(now, tracker.Bindings)) tracker.Set(now, timings);
            }
        };
        reader.Changed += change => { lock (tracking) tracker.Apply(change, reader.Completed(tracker.Bindings, change), Environment.TickCount64); };
        reader.Polled += () =>
        {
            var now = Environment.TickCount64;
            lock (tracking) tracker.Tick(now, reader.Held);
            lock (headLock) head?.Beat(now);
        };
        var presser = new Thread(() =>
        {
            foreach (var binding in presses.GetConsumingEnumerable())
            {
                if (HeadViewAction.Find(binding.Action) is not null) { Log($"{NameOf(binding)}: {binding}"); continue; }
                if (!ForDcs(binding, ProcessInFront(), Volatile.Read(ref inFlight))) { Log($"{BridgeAction.Find(binding.Action)!.Name}: {binding} -> not pressed: another window is in front of DCS"); continue; }
                sounds.Before(binding);
                BridgePress? direct; lock (insideLock) direct = inside?.Press(binding.Action);
                var result = direct ?? sender.Press(binding.Bridge); sounds.After(binding);
                Log($"{BridgeAction.Find(binding.Action)!.Name}: {binding} -> " + direct switch
                {
                    BridgePress.Pressed => "taken by its module in DCS", not null => "its module in DCS did not take it", _ => $"{binding.Bridge} "
                } + (direct is not null ? "" : result switch
                {
                    BridgePress.Pressed => "pressed", BridgePress.NotTaken => "was not taken by Windows", _ => "not pressed: another of Ctrl, Alt and Shift was held"
                }));
            }
        }) { IsBackground = true, Name = "Bridge keys" };
        // Sign-out, or the console closed by hand: whatever is held is let go before Windows ends the process.
        void End(PosixSignalContext context) { context.Cancel = true; stopping.Set(); finished.WaitOne(TimeSpan.FromSeconds(3)); }
        PosixSignalRegistration[] signals = [.. new[] { PosixSignal.SIGINT, PosixSignal.SIGTERM, PosixSignal.SIGHUP }.Select(s => PosixSignalRegistration.Create(s, End))];
        try
        {
            try { reader.Start(); } catch (Win32Exception e) { Log("The keyboard cannot be read: " + e.Message); return 1; }
            if (reader.ControllerProblem is { } problem) Log("The controllers cannot be read: " + problem);
            presser.Start();
            for (int? following = pid; following is { } current;)
            {
                Attach(current);
                var reason = WaitForExit(current, stopping, standDown, Reload);
                if (reason is not null) { Log(reason); return 0; }
                following = null;
                var deadline = DateTime.UtcNow + RestartGrace;
                while (following is null && DateTime.UtcNow < deadline)
                {
                    following = Follow(BoostRuntime.DcsCandidates(), current, executable);
                    if (following is null && WaitHandle.WaitAny([stopping, standDown], 1000) != WaitHandle.WaitTimeout) { Log("Stopped while waiting for DCS."); return 0; }
                }
                Log(following is { } next ? $"DCS PID {current} ended and DCS started again (PID {next})." : "DCS ended.");
            }
            return 0;
        }
        finally
        {
            reader.Dispose(); presses.CompleteAdding(); sender.Dispose();
            if (presser.IsAlive) presser.Join(1500); // a press inside DCS waits up to a second
            Attach(null);
            finished.Set();
            foreach (var signal in signals) signal.Dispose();
        }
    }

    /// <summary>The press can be meant for DCS, by the rule of every in-flight key (dcsvr_keys.h, ForDcs): with Shift and Ctrl or
    /// Alt always, anything else only with DCS in front. Some parts in DCS take a press from here without asking.</summary>
    internal static bool ForDcs(KeyBinding binding, int inFront, int dcs) => binding.Modifiers > 4 || inFront == dcs;
    private static int ProcessInFront() => GetForegroundWindow() is var window && window != 0 && GetWindowThreadProcessId(window, out var process) != 0 ? (int)process : 0;
    [DllImport("user32.dll")] private static extern nint GetForegroundWindow();
    [DllImport("user32.dll")] private static extern uint GetWindowThreadProcessId(nint window, out uint process);

    /// <summary>Until this DCS ends (null) or the reader is told to stop (why).</summary>
    private static string? WaitForExit(int pid, WaitHandle stopping, WaitHandle standDown, Action everyFewSeconds)
    {
        Process process;
        try { process = Process.GetProcessById(pid); } catch (ArgumentException) { return null; }
        using (process)
        {
            BoostRuntime.ProcessExitWaitHandle exited;
            // One handle, opened once: a recycled PID never keeps the reader alive.
            try { exited = new(process.SafeHandle); }
            catch (InvalidOperationException) { return null; }
            catch (Win32Exception e) { return "DCS cannot be watched: " + e.Message; }
            using (exited)
                while (true)
                    switch (WaitHandle.WaitAny([stopping, standDown, exited], FileCheck))
                    {
                        case 0: return "Stopped.";
                        case 1: return "Another launch takes over.";
                        case 2: return null;
                        default: everyFewSeconds(); break;
                    }
        }
    }
}
