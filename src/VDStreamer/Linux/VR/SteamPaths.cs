using System;
using System.Collections.Generic;
using System.IO;
using System.Linq;
using System.Text.Json;
using System.Text.RegularExpressions;
using VDStreamer.Vendor;

namespace VDStreamer.Linux.VR;

internal static class SteamPaths
{
    private static string Read(string path)
    {
        try { return File.ReadAllText(path); }
        catch (IOException) { return ""; }
        catch (UnauthorizedAccessException) { return ""; }
    }

    private static IEnumerable<string> Libraries()
    {
        var roots = new HashSet<string> {
            Path.Combine(Paths.Home, ".steam/root"), Path.Combine(Paths.Home, ".steam/steam"),
            Path.Combine(Paths.DataHome, "Steam"), Path.Combine(Paths.Home, ".local/share/Steam"),
            Path.Combine(Paths.Home, ".var/app/com.valvesoftware.Steam/.local/share/Steam"),
        };
        string client = Environment.GetEnvironmentVariable("STEAM_COMPAT_CLIENT_INSTALL_PATH");
        if (!string.IsNullOrEmpty(client) && Path.IsPathFullyQualified(client)) roots.Add(client);
        foreach (string root in roots.ToArray())
            foreach (string file in new[] { "steamapps/libraryfolders.vdf", "config/libraryfolders.vdf" })
            {
                foreach (Match m in Regex.Matches(Read(Path.Combine(root, file)), @"""path""\s*""(/[^""]+)""", RegexOptions.IgnoreCase))
                    roots.Add(m.Groups[1].Value);
            }
        return roots;
    }

    private static string Install(string root, int id, string fallback)
    {
        string apps = Path.Combine(root, "steamapps");
        string manifest = Read(Path.Combine(apps, $"appmanifest_{id}.acf"));
        string name = Regex.Match(manifest, @"""installdir""\s*""([^""/]+)""", RegexOptions.IgnoreCase).Groups[1].Value;
        if (name is "" or "." or "..") name = fallback;
        return Path.Combine(apps, "common", name);
    }

    internal static IEnumerable<string> RuntimeRoots()
    {
        foreach (string root in Libraries())
        {
            yield return Install(root, 4690330, "LegacySteamRuntime");
            yield return Install(root, 1070560, "SteamLinuxRuntime");
            yield return Path.Combine(root, "ubuntu12_32");
        }
    }

    internal static IEnumerable<string> VrRoots()
    {
        foreach (string root in Libraries()) yield return Install(root, 250820, "SteamVR");
        var registered = new List<string>();
        try
        {
            using var doc = JsonDocument.Parse(Read(Path.Combine(Paths.ConfigHome, "openvr/openvrpaths.vrpath")));
            if (doc.RootElement.ValueKind == JsonValueKind.Object &&
                doc.RootElement.TryGetProperty("runtime", out var paths) && paths.ValueKind == JsonValueKind.Array)
                foreach (var path in paths.EnumerateArray())
                    if (path.ValueKind == JsonValueKind.String && Path.IsPathFullyQualified(path.GetString()))
                        registered.Add(path.GetString());
        }
        catch (JsonException) { }
        foreach (string path in registered) yield return path;
    }
}
