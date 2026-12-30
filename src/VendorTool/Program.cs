using System;
using System.IO;
using System.Linq;
using Mono.Cecil;
using VDStreamer;
using VDStreamer.Vendor;

// Usage:
//   vdstreamer-vendor --pkg VirtualDesktop.Streamer.Setup.pkg --target build/vendor
//   vdstreamer-vendor --facade --vendor build/vendor --refpack <ref/net8.0> --out build/vendor-ref/System.Private.CoreLib.dll
string pkg = null, target = null, vendor = null, refpack = null, output = null;
bool facade = false;
for (int i = 0; i < args.Length; i++)
{
    switch (args[i])
    {
        case "--pkg": pkg = args[++i]; break;
        case "--target": target = args[++i]; break;
        case "--facade": facade = true; break;
        case "--vendor": vendor = args[++i]; break;
        case "--refpack": refpack = args[++i]; break;
        case "--out": output = args[++i]; break;
    }
}
try
{
    if (facade)
    {
        if (vendor == null || refpack == null || output == null)
        {
            Console.Error.WriteLine("usage: vdstreamer-vendor --facade --vendor DIR --refpack DIR --out FILE");
            return 64;
        }
        CoreLibFacade.Generate(vendor, refpack, output);
        // Both vendor packages report 1.34.25. Only the newer MediaReader
        // takes the negotiated Annex B flag after the headset type.
        using var ffmpeg = AssemblyDefinition.ReadAssembly(Path.Combine(vendor, "VirtualDesktop.FFmpeg.dll"));
        var reader = ffmpeg.MainModule.GetType("VirtualDesktop.FFmpeg.MediaReader");
        bool annexB = reader.Methods.Any(m => m.IsConstructor && m.Parameters.Count == 6
            && m.Parameters[2].ParameterType.MetadataType == MetadataType.Boolean);
        File.WriteAllText(Path.Combine(Path.GetDirectoryName(Path.GetFullPath(output)), "media-reader.txt"),
            annexB ? "VD_READER_ANNEX_B" : "VD_READER_LEGACY");
        return 0;
    }
    if (pkg == null || target == null)
    {
        Console.Error.WriteLine("usage: vdstreamer-vendor --pkg FILE --target DIR");
        return 64;
    }
    VendorManager.InstallFromPkg(Path.GetFullPath(pkg), Path.GetFullPath(target), Console.WriteLine);
    return 0;
}
catch (Exception ex)
{
    Console.Error.WriteLine("error: " + ex);
    return 1;
}
