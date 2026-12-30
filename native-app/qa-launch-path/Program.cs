using System.Reflection;
using System.Runtime.Loader;
string temp = Directory.CreateTempSubdirectory("astriq-launch-").FullName;
Environment.SetEnvironmentVariable("XDG_DATA_HOME", temp);
Environment.SetEnvironmentVariable("XDG_CONFIG_HOME", temp);
try
{
    Directory.CreateDirectory(Path.Combine(temp, "vdstreamer"));
    File.WriteAllText(Path.Combine(temp, "vdstreamer/StreamerSettings.json"), """{"SteamVRBridgeEnabled":true}""");
    string root = Path.GetFullPath("build/publish-native");
    AssemblyLoadContext.Default.Resolving += (context, name) => { string file = Path.Combine(root, name.Name + ".dll"); return File.Exists(file) ? context.LoadFromAssemblyPath(file) : null; };
    var a = AssemblyLoadContext.Default.LoadFromAssemblyPath(Path.Combine(root, "vdstreamer.dll"));
    if ((int)a.GetType("VDStreamer.Program")!.GetMethod("Main")!.Invoke(null, new object[] { new[] { "settings" } })! != 0) throw new Exception("Init failed");
    var launcher = a.GetType("VDStreamer.Linux.SteamVRLauncher")!;
    var nativeStart = (System.Diagnostics.ProcessStartInfo)launcher.GetMethod("BuildStartInfo", BindingFlags.Static | BindingFlags.NonPublic)!.Invoke(null, null)!;
    if (!nativeStart.FileName.EndsWith("/bin/vrmonitor.sh") || nativeStart.ArgumentList.Count != 0 || nativeStart.Environment.ContainsKey("VK_DRIVER_FILES") || nativeStart.Environment.ContainsKey("LD_PRELOAD")) throw new Exception("Host SteamVR launch path is incorrect");
    string sslDirectory = nativeStart.Environment["LD_LIBRARY_PATH"]!;
    if (!sslDirectory.StartsWith(Environment.GetEnvironmentVariable("XDG_DATA_HOME")!)) throw new Exception("SSL compatibility escaped private app data");
    foreach (string library in new[] { "libssl.so", "libcrypto.so", "libssl.so.1.0.0", "libcrypto.so.1.0.0" }) if (!File.Exists(Path.Combine(sslDirectory, library))) throw new Exception("Valve SSL compatibility library missing");
    Console.WriteLine(File.ResolveLinkTarget(Path.Combine(sslDirectory, "libssl.so"), true));
    var qt = Path.Combine(Path.GetDirectoryName(nativeStart.FileName)!, "linux64/qt/lib");
    var check = new System.Diagnostics.ProcessStartInfo("python3");
    check.Environment["LD_LIBRARY_PATH"] = sslDirectory + ":" + qt;
    check.ArgumentList.Add("-c");
    check.ArgumentList.Add("import ctypes; qt=ctypes.CDLL('libQt5Network.so.5'); assert qt._ZN10QSslSocket11supportsSslEv(); print('Qt SSL OK')");
    using var probe = System.Diagnostics.Process.Start(check)!;
    probe.WaitForExit();
    if (probe.ExitCode != 0) throw new Exception("Qt SSL probe failed");

    // Exercise split Steam libraries, relocated client, custom install names and stale links.
    Environment.SetEnvironmentVariable("HOME", temp);
    Environment.SetEnvironmentVariable("STEAM_COMPAT_CLIENT_INSTALL_PATH", null);
    string client = Path.Combine(temp, "Client path");
    string games = Path.Combine(temp, "Disk one");
    string tools = Path.Combine(temp, "Disk two");
    Directory.CreateDirectory(Path.Combine(temp, ".steam"));
    Directory.CreateDirectory(Path.Combine(client, "steamapps"));
    Directory.CreateSymbolicLink(Path.Combine(temp, ".steam/root"), client);
    File.WriteAllText(Path.Combine(client, "steamapps/libraryfolders.vdf"), $"\"path\" \"{games}\"\n\"path\" \"{tools}\"");
    string vr = Path.Combine(games, "steamapps/common/My VR/bin");
    Directory.CreateDirectory(Path.Combine(vr, "linux64"));
    File.WriteAllText(Path.Combine(games, "steamapps/appmanifest_250820.acf"), "\"installdir\" \"My VR\"");
    File.WriteAllText(Path.Combine(vr, "linux64/vrpathreg"), "");
    File.WriteAllText(Path.Combine(vr, "vrmonitor.sh"), "");
    string libs = Path.Combine(tools, "steamapps/common/My Runtime/steam-runtime/lib/x86_64-linux-gnu");
    Directory.CreateDirectory(libs);
    File.WriteAllText(Path.Combine(tools, "steamapps/appmanifest_1070560.acf"), "\"installdir\" \"My Runtime\"");
    foreach (string lib in new[] { "libssl.so.1.0.0", "libcrypto.so.1.0.0" })
        File.Copy(Path.Combine(sslDirectory, lib), Path.Combine(libs, lib));
    var split = (System.Diagnostics.ProcessStartInfo)launcher.GetMethod("BuildStartInfo", BindingFlags.Static | BindingFlags.NonPublic)!.Invoke(null, null)!;
    if (split.FileName != Path.Combine(vr, "vrmonitor.sh") ||
       File.ResolveLinkTarget(Path.Combine(sslDirectory, "libssl.so"), true)!.FullName != Path.Combine(libs, "libssl.so.1.0.0"))
        throw new Exception("Relocated Steam library discovery failed");
    Console.WriteLine("Split libraries and custom names OK");
}
finally { Directory.Delete(temp, true); }
