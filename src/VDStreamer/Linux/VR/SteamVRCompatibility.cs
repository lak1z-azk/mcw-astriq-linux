using System;
using System.IO;
using VDStreamer.Vendor;

namespace VDStreamer.Linux.VR;

internal static class SteamVRCompatibility
{
    // Valve's Qt 5.5 uses the OpenSSL 1.0 ABI. Loading host OpenSSL 3 makes
    // QSslSocket::systemCaCertificates crash. Use Valve's installed Scout
    // libraries only for this child process; never replace host libraries.
    internal static string PrepareSslLibraries()
    {
        foreach (string runtime in SteamPaths.RuntimeRoots())
        {
            string source = Path.Combine(runtime, "steam-runtime/lib/x86_64-linux-gnu");
            if (!Is64BitElf(Path.Combine(source, "libssl.so.1.0.0")) || !Is64BitElf(Path.Combine(source, "libcrypto.so.1.0.0"))) continue;
            string directory = Path.Combine(Paths.DataDir, "steamvr-compat", "openssl-1.0");
            Directory.CreateDirectory(directory);
            foreach (string library in new[] { "libssl", "libcrypto" })
            {
                string target = Path.Combine(source, library + ".so.1.0.0");
                foreach (string suffix in new[] { ".so", ".so.1.0.0" })
                {
                    string link = Path.Combine(directory, library + suffix);
                    if (new FileInfo(link).LinkTarget == target) continue;
                    string temporary = link + ".new";
                    File.Delete(temporary); File.CreateSymbolicLink(temporary, target); File.Move(temporary, link, true);
                }
            }
            return directory;
        }
        throw new IOException("SteamVR needs Valve’s 64-bit OpenSSL 1.0 libraries. Install or verify Steam Linux Runtime (scout) in Steam.");
    }
    private static bool Is64BitElf(string path)
    {
        try { using var file = File.OpenRead(path); Span<byte> header = stackalloc byte[5]; return file.Read(header) == 5 && header[0] == 127 && header[1] == 'E' && header[2] == 'L' && header[3] == 'F' && header[4] == 2; }
        catch (IOException) { return false; }
    }
}
