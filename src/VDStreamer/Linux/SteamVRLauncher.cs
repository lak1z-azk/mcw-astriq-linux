using System;
using System.Diagnostics;
using System.IO;
using System.Threading.Tasks;
using NLog;
using VDStreamer.Vendor;
using VDStreamer.Linux.VR;

namespace VDStreamer.Linux;

// Handles an explicit LaunchStreamVR message from the authenticated headset.
// There is deliberately no connection event or automatic launch path.
internal static class SteamVRLauncher
{
    private static readonly Logger Logger = LogManager.GetLogger("SteamVR");
    private static readonly object Gate = new();
    private static DateTime _lastLaunch;
    public static string LastError { get; private set; }

    public static bool IsInstalled => VrDriverInstaller.FindPathReg() != null
        && (VrBridge.Enabled || SystemInfo.CommandExists("steam"));

    internal static ProcessStartInfo BuildStartInfo()
    {
        string reg = VrDriverInstaller.FindPathReg();
        string script = reg == null ? null : Path.Combine(Path.GetDirectoryName(Path.GetDirectoryName(reg)), "vrmonitor.sh");
        var start = new ProcessStartInfo { UseShellExecute = false };
        if (VrBridge.Enabled && script != null && File.Exists(script))
        {
            // The current ALVR Linux workaround uses Valve's host-side
            // vrmonitor.sh, avoiding a Steam runtime ABI/ICD mix in vrserver.
            start.FileName = script;
            foreach (string key in new[] { "LD_LIBRARY_PATH", "LD_PRELOAD", "STEAMVR_VRENV", "VRCOMPOSITOR_LD_LIBRARY_PATH", "VK_DRIVER_FILES", "VK_ICD_FILENAMES", "PRESSURE_VESSEL_RUNTIME", "PRESSURE_VESSEL_RUNTIME_BASE" }) start.Environment.Remove(key);
            start.Environment.Remove("VK_INSTANCE_LAYERS");
            start.Environment["LD_LIBRARY_PATH"] = SteamVRCompatibility.PrepareSslLibraries();
        }
        else
        {
            start.FileName = "steam"; start.ArgumentList.Add("-applaunch"); start.ArgumentList.Add("250820");
        }
        return start;
    }

    // Keep native stdout/stderr and the monitor's exit status even when the
    // AppImage was started from the desktop with no terminal attached.
    private static void StartObserved(ProcessStartInfo start)
    {
        string directory = Path.Combine(Paths.DataDir, "logs");
        Directory.CreateDirectory(directory);
        string log = Path.Combine(directory, "SteamVR-launch-latest.log");
        File.WriteAllText(log, $"{DateTimeOffset.Now:O} Launch: {start.FileName}\n");
        var writeGate = new object(); long written = 0;
        void Append(string text)
        {
            if (text == null) return;
            lock (writeGate)
            {
                if (written >= 1024 * 1024) return;
                string line = text.Length > 4096 ? text[..4096] : text;
                try { File.AppendAllText(log, line + "\n"); written += line.Length + 1; }
                catch (IOException) { }
            }
        }
        start.RedirectStandardOutput = start.RedirectStandardError = true;
        var process = new Process { StartInfo = start, EnableRaisingEvents = true };
        process.OutputDataReceived += (_, e) => Append(e.Data);
        process.ErrorDataReceived += (_, e) => Append(e.Data);
        process.Exited += (_, _) =>
        {
            int code = process.ExitCode;
            Logger.Info($"SteamVR launch process {process.Id} exited with code {code}; details: {log}");
            Append($"{DateTimeOffset.Now:O} Exit code: {code}");
            if (code != 0) LastError = $"SteamVR launcher exited ({code}); see SteamVR-launch-latest.log";
        };
        try
        {
            if (!process.Start()) throw new IOException("SteamVR launch process did not start");
            Append($"PID: {process.Id}"); process.BeginOutputReadLine(); process.BeginErrorReadLine();
        }
        catch { process.Dispose(); throw; }
        _ = Task.Run(async () => { try { await process.WaitForExitAsync().ConfigureAwait(false); } finally { process.Dispose(); } });
    }

    public static bool LaunchFromHeadset()
    {
        lock (Gate)
        {
            if ((DateTime.UtcNow - _lastLaunch).TotalSeconds < 5) return false;
            if (!IsInstalled) { bool requested = SteamVRRuntime.RequestInstallation(); if (requested) _lastLaunch = DateTime.UtcNow; Logger.Warn(SteamVRRuntime.LastError); return requested; }
            try
            {
                LastError = null;
                if (!SteamVRRuntime.EnsureDefault()) { Logger.Error(SteamVRRuntime.LastError); return false; }
                if (!VrDriverInstaller.TryInstall()) { Logger.Error(VrDriverInstaller.LastError); return false; }
                VrBridge.RequestLaunch();
                if (Process.GetProcessesByName("vrserver").Length > 0 || Process.GetProcessesByName("vrmonitor").Length > 0)
                {
                    Logger.Info("SteamVR already running; ignoring duplicate headset launch request");
                    return true;
                }
                var start = BuildStartInfo();
                StartObserved(start);
                _lastLaunch = DateTime.UtcNow;
                Logger.Info("SteamVR launch requested by the headset menu");
                return true;
            }
            catch (Exception error) { LastError = error.Message; Logger.Error(error, "Could not launch SteamVR"); return false; }
        }
    }
}
