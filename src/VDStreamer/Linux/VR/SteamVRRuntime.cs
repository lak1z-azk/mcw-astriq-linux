using System;
using System.IO;
using System.Diagnostics;
using System.Text.Json;
using VDStreamer.Vendor;

namespace VDStreamer.Linux.VR;

internal static class SteamVRRuntime
{
    public static string LastError { get; private set; }
    public static string ManifestPath
    {
        get
        {
            string reg = VrDriverInstaller.FindPathReg();
            return reg == null ? null : Path.Combine(Path.GetDirectoryName(Path.GetDirectoryName(Path.GetDirectoryName(reg))), "steamxr_linux64.json");
        }
    }
    private static string ActivePath => Path.Combine(Paths.ConfigHome, "openxr", "1", "active_runtime.json");
    private static string PreferredSelector
    {
        get { string arch = Path.Combine(Path.GetDirectoryName(ActivePath), "active_runtime.x86_64.json"); return File.Exists(arch) || new FileInfo(arch).LinkTarget != null ? arch : ActivePath; }
    }
    public static bool RequestInstallation()
    {
        try
        {
            var start = new ProcessStartInfo("steam") { UseShellExecute = false };
            start.ArgumentList.Add("steam://install/250820");
            using var process = Process.Start(start);
            LastError = "SteamVR installation opened in Steam. Complete the installation and start VR again.";
            return process != null;
        }
        catch (Exception ex) { LastError = ex.Message; return false; }
    }
    public static object Status
    {
        get
        {
            string manifest = ManifestPath;
            return new { installed = ValidManifest(manifest), selected = IsSelected(PreferredSelector, manifest), manifest, error = LastError };
        }
    }
    private static bool ValidManifest(string path)
    {
        try
        {
            if (path == null || !File.Exists(path)) return false;
            using var json = JsonDocument.Parse(File.ReadAllText(path));
            string library = json.RootElement.GetProperty("runtime").GetProperty("library_path").GetString();
            return !string.IsNullOrEmpty(library) && File.Exists(Path.IsPathRooted(library) ? library : Path.Combine(Path.GetDirectoryName(path), library));
        }
        catch (Exception) { return false; }
    }
    private static bool IsSelected(string active, string manifest)
    {
        if (!ValidManifest(manifest) || !File.Exists(active)) return false;
        try
        {
            string target = new FileInfo(active).ResolveLinkTarget(true)?.FullName;
            if (target != null && Path.GetFullPath(target) == Path.GetFullPath(manifest)) return true;
            using var a = JsonDocument.Parse(File.ReadAllText(active));
            using var b = JsonDocument.Parse(File.ReadAllText(manifest));
            return a.RootElement.GetProperty("runtime").GetProperty("library_path").GetString() == b.RootElement.GetProperty("runtime").GetProperty("library_path").GetString();
        }
        catch (Exception) { return false; }
    }
    public static bool EnsureDefault()
    {
        try
        {
            string manifest = ManifestPath;
            if (!ValidManifest(manifest)) throw new IOException("SteamVR OpenXR runtime is missing or incomplete; install/repair SteamVR in Steam");
            Directory.CreateDirectory(Path.GetDirectoryName(ActivePath));
            Select(ActivePath, manifest);
            // Respect loader precedence without creating a sticky architecture
            // override on systems that only used the generic runtime selector.
            string arch = Path.Combine(Path.GetDirectoryName(ActivePath), "active_runtime.x86_64.json");
            if (File.Exists(arch) || new FileInfo(arch).LinkTarget != null) Select(arch, manifest);
            LastError = null; return true;
        }
        catch (Exception ex) { LastError = ex.Message; return false; }
    }
    private static void Select(string active, string manifest)
    {
        if (IsSelected(active, manifest)) return;
        var old = new FileInfo(active); string backup = active + ".before-vd-steamvr";
        if (!File.Exists(backup) && new FileInfo(backup).LinkTarget == null)
        {
            if (old.LinkTarget != null) File.CreateSymbolicLink(backup, old.LinkTarget);
            else if (old.Exists) File.Copy(active, backup);
        }
        string temp = active + ".vd-new";
        File.Delete(temp); File.CreateSymbolicLink(temp, Path.GetFullPath(manifest));
        File.Move(temp, active, true);
    }
}
