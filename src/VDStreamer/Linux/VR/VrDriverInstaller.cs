using System;
using System.Diagnostics;
using System.IO;
using System.Linq;
using System.Text.Json;
using VDStreamer.Vendor;

namespace VDStreamer.Linux.VR;

internal static class VrDriverInstaller
{
    public static string LastError { get; private set; }
    public static bool IsBlocked
    {
        get
        {
            try
            {
                string registry = Path.Combine(Paths.ConfigHome, "openvr", "openvrpaths.vrpath");
                if (!File.Exists(registry)) return false;
                using var paths = JsonDocument.Parse(File.ReadAllText(registry));
                string folder = paths.RootElement.GetProperty("config")[0].GetString();
                string file = Path.Combine(folder, "steamvr.vrsettings");
                if (!File.Exists(file)) return false;
                using var settings = JsonDocument.Parse(File.ReadAllText(file));
                return settings.RootElement.TryGetProperty("driver_vdlinux", out var driver) && driver.TryGetProperty("blocked_by_safe_mode", out var blocked) && blocked.ValueKind == JsonValueKind.True;
            }
            catch (Exception) { return false; }
        }
    }
    public static bool TryInstall()
    {
        if (!VrBridge.Enabled) return true;
        try
        {
            string source = Environment.GetEnvironmentVariable("VDSTREAMER_VR_DRIVER_DIR") ?? Path.Combine(AppContext.BaseDirectory, "openvr-driver");
            if (!File.Exists(Path.Combine(source, "bin/linux64/driver_vdlinux.so"))) throw new IOException("Packaged VD Linux OpenVR driver is missing");
            string destination = Path.Combine(Paths.DataDir, "openvr-driver", "1.5.0");
            Directory.CreateDirectory(destination);
            foreach (string file in Directory.GetFiles(source, "*", SearchOption.AllDirectories))
            {
                string target = Path.Combine(destination, Path.GetRelativePath(source, file));
                Directory.CreateDirectory(Path.GetDirectoryName(target));
                // Never truncate a shared library that SteamVR may have mapped.
                if (File.Exists(target) && File.ReadAllBytes(file).AsSpan().SequenceEqual(File.ReadAllBytes(target))) continue;
                string temp = target + ".new"; File.Copy(file, temp, true); File.Move(temp, target, true);
            }
            string reg = FindPathReg() ?? throw new IOException("SteamVR vrpathreg was not found");
            string paths = Path.Combine(Paths.ConfigHome, "openvr", "openvrpaths.vrpath");
            string backup = paths + ".before-vdlinux-1.5";
            if (File.Exists(paths) && !File.Exists(backup)) File.Copy(paths, backup);
            var info = new ProcessStartInfo(reg) { UseShellExecute = false, RedirectStandardOutput = true, RedirectStandardError = true };
            info.ArgumentList.Add("adddriver"); info.ArgumentList.Add(destination);
            info.Environment["LD_LIBRARY_PATH"] = Path.GetDirectoryName(reg);
            using var process = Process.Start(info) ?? throw new IOException("vrpathreg did not start");
            if (!process.WaitForExit(5000)) { process.Kill(); throw new IOException("vrpathreg timed out"); }
            if (process.ExitCode != 0) throw new IOException("vrpathreg could not register VD Linux driver: " + process.StandardError.ReadToEnd().Trim());
            if (IsBlocked) { LastError = "SteamVR blocked the Astriq VR add-on after a crash. The safety block remains enabled."; return false; }
            LastError = null; return true;
        }
        catch (Exception ex) { LastError = ex.Message; return false; }
    }
    internal static string FindPathReg()
    {
        return SteamPaths.VrRoots().Select(root => Path.Combine(root, "bin/linux64/vrpathreg")).FirstOrDefault(File.Exists);
    }
}
