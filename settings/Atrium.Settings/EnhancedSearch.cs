using System.ComponentModel;
using System.Diagnostics;
using System.Runtime.InteropServices;

namespace Atrium.Settings;

// 增强搜索: the AtriumIndexer service (native/indexer) that reads every NTFS drive's file table, so
// Spotlight finds any file by name. Installing or removing it takes an administrator: the indexer runs
// elevated (one UAC prompt) and the switch shows what the service manager says afterwards.
internal static class EnhancedSearch
{
    private const string ServiceName = "AtriumIndexer";
    private const uint ScManagerConnect = 0x0001, ServiceQueryStatus = 0x0004, ServiceRunning = 0x4;
    private const int ErrorCancelled = 1223;

    [StructLayout(LayoutKind.Sequential)]
    private struct ServiceStatus
    {
        public uint Type, State, ControlsAccepted, Win32ExitCode, SpecificExitCode, CheckPoint, WaitHint;
    }

    [DllImport("advapi32.dll", CharSet = CharSet.Unicode, EntryPoint = "OpenSCManagerW", SetLastError = true)]
    private static extern IntPtr OpenSCManager(string? machine, string? database, uint access);
    [DllImport("advapi32.dll", CharSet = CharSet.Unicode, EntryPoint = "OpenServiceW", SetLastError = true)]
    private static extern IntPtr OpenService(IntPtr manager, string name, uint access);
    [DllImport("advapi32.dll", SetLastError = true)]
    private static extern bool QueryServiceStatus(IntPtr service, out ServiceStatus status);
    [DllImport("advapi32.dll")]
    private static extern bool CloseServiceHandle(IntPtr handle);

    public enum State { Missing, Stopped, Running }

    public static State Query()
    {
        IntPtr manager = OpenSCManager(null, null, ScManagerConnect);
        if (manager == IntPtr.Zero) return State.Missing;
        try
        {
            IntPtr service = OpenService(manager, ServiceName, ServiceQueryStatus);
            if (service == IntPtr.Zero) return State.Missing;
            try
            {
                return QueryServiceStatus(service, out var status) && status.State == ServiceRunning ? State.Running : State.Stopped;
            }
            finally { CloseServiceHandle(service); }
        }
        finally { CloseServiceHandle(manager); }
    }

    // AtriumIndexer.exe sits next to Atrium.exe, one folder up from the settings app.
    public static string IndexerPath => Path.GetFullPath(Path.Combine(AppContext.BaseDirectory, "..", "AtriumIndexer.exe"));

    // The installed service runs its own copy (--install puts it in Program Files).
    private static string InstalledPath =>
        Path.Combine(Environment.GetFolderPath(Environment.SpecialFolder.ProgramFiles), "Atrium", "Indexer", "AtriumIndexer.exe");

    // An indexer's build: its file version's last part (kIndexerBuild); 0 for one from before builds were numbered.
    private static int Build(string path) => File.Exists(path) ? FileVersionInfo.GetVersionInfo(path).FilePrivatePart : 0;

    // The service runs an older indexer than this copy of Atrium carries: --install again upgrades it in place.
    public static bool Outdated() => Query() != State.Missing && Build(IndexerPath) > Build(InstalledPath);

    // Null when it went through; else why not (declined at the prompt, the indexer missing, or its exit code).
    public static async Task<string?> SetAsync(bool install)
    {
        if (!File.Exists(IndexerPath)) return Loc.T("The indexer is missing from this copy of Atrium.");
        try
        {
            using var process = Process.Start(new ProcessStartInfo(IndexerPath, install ? "--install" : "--uninstall")
            {
                UseShellExecute = true,
                Verb = "runas",
                WindowStyle = ProcessWindowStyle.Hidden,
            });
            if (process == null) return Loc.T("The indexer did not start.");
            await process.WaitForExitAsync();
            return process.ExitCode == 0 ? null : Loc.F("The indexer stopped with code {0}.", process.ExitCode);
        }
        catch (Win32Exception ex) when (ex.NativeErrorCode == ErrorCancelled)
        {
            return Loc.T("Administrator permission was not given.");
        }
    }
}
