using System;
using System.Collections.Generic;
using System.Diagnostics;
using System.Globalization;
using System.IO;
using System.Runtime.InteropServices;
using System.Threading;

namespace VDStreamer.Linux.Input;

// Observes only mouse motion/buttons, never keyboard events. No event payload
// or coordinates are stored; only a recent-activity timestamp is retained.
internal static class PhysicalMouseMonitor
{
    private static Thread _thread;
    private static volatile bool _stopping;
    private static long _lastActivity;
    private static int _devices;
    public static bool Available => Volatile.Read(ref _devices) > 0;
    public static bool Active => Interlocked.Read(ref _lastActivity) > 0 && Stopwatch.GetElapsedTime(Interlocked.Read(ref _lastActivity)).TotalSeconds < 1.5;
    [DllImport("libc", SetLastError = true)] private static extern int open([MarshalAs(UnmanagedType.LPUTF8Str)] string path, int flags);
    [DllImport("libc", SetLastError = true)] private static extern nint read(int fd, [Out] byte[] bytes, nuint count);
    [DllImport("libc")] private static extern int close(int fd);
    public static bool IsMouseActivity(ushort type, ushort code, int value) =>
        (type == 2 && code <= 8 && value != 0) || (type == 1 && code >= 272 && code <= 279);
    public static void Start()
    {
        if (_thread != null) return;
        _stopping = false;
        _thread = new Thread(Run) { Name = "Physical mouse priority", IsBackground = true };
        _thread.Start();
    }
    public static void Stop() { _stopping = true; _thread?.Join(1500); _thread = null; }
    private static void Run()
    {
        var devices = new Dictionary<string, int>(); var bytes = new byte[24 * 64]; long nextScan = 0;
        try
        {
            while (!_stopping)
            {
                if (Stopwatch.GetTimestamp() >= nextScan)
                {
                    nextScan = Stopwatch.GetTimestamp() + Stopwatch.Frequency * 4;
                    foreach (string directory in Directory.GetDirectories("/sys/class/input", "event*"))
                    {
                        string name = Path.GetFileName(directory);
                        if (devices.ContainsKey(name)) continue;
                        try
                        {
                            string label = File.ReadAllText(Path.Combine(directory, "device/name")).Trim();
                            if (label.StartsWith("Virtual Desktop", StringComparison.OrdinalIgnoreCase)) continue;
                            string rel = File.ReadAllText(Path.Combine(directory, "device/capabilities/rel")).Trim().Replace(" ", "");
                            if (!ulong.TryParse(rel, NumberStyles.HexNumber, CultureInfo.InvariantCulture, out ulong axes) || (axes & 3) != 3) continue;
                            int fd = open("/dev/input/" + name, 0x800 | 0x80000); // read-only, nonblocking, close-on-exec
                            if (fd >= 0) devices.Add(name, fd);
                        }
                        catch (IOException) { }
                        catch (UnauthorizedAccessException) { }
                    }
                    Volatile.Write(ref _devices, devices.Count);
                }
                foreach (var item in new List<KeyValuePair<string, int>>(devices))
                {
                    int count = (int)read(item.Value, bytes, (nuint)bytes.Length);
                    if (count == 0 || (count < 0 && Marshal.GetLastPInvokeError() != 11)) { close(item.Value); devices.Remove(item.Key); continue; }
                    for (int i = 0; i + 24 <= count; i += 24)
                    {
                        if (IsMouseActivity(BitConverter.ToUInt16(bytes, i + 16), BitConverter.ToUInt16(bytes, i + 18), BitConverter.ToInt32(bytes, i + 20)))
                            Interlocked.Exchange(ref _lastActivity, Stopwatch.GetTimestamp());
                    }
                }
                Thread.Sleep(10);
            }
        }
        catch (IOException) { }
        catch (UnauthorizedAccessException) { }
        finally { foreach (int fd in devices.Values) close(fd); Volatile.Write(ref _devices, 0); }
    }
}
