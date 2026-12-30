using System;
using System.IO;
using System.Net.Sockets;
using System.Text;
using System.Text.Json;

namespace VDStreamer.Linux;

// Use the already-running Qt/XWayland process instead of wl-clipboard's
// temporary focus-grabbing surface. Missing providers never fall back to it.
internal static class NativeClipboard
{
    private const int MaxMessageBytes = 2 * 1024 * 1024;
    public static bool Enabled => Environment.GetEnvironmentVariable("VDSTREAMER_NATIVE_GUI") == "1";
    public static string Read()
    {
        using JsonDocument response = Exchange(new { command = "read" });
        return response != null && response.RootElement.TryGetProperty("text", out var text) && text.ValueKind == JsonValueKind.String ? text.GetString() : null;
    }
    public static bool Write(string text)
    {
        using JsonDocument response = Exchange(new { command = "write", text });
        return response != null;
    }
    private static JsonDocument Exchange(object request)
    {
        string path = Environment.GetEnvironmentVariable("VDSTREAMER_CLIPBOARD_SOCKET");
        if (string.IsNullOrEmpty(path) || !Path.IsPathFullyQualified(path)) return null;
        byte[] payload = Encoding.UTF8.GetBytes(JsonSerializer.Serialize(request) + "\n");
        if (payload.Length > MaxMessageBytes) return null;
        try
        {
            using var socket = new Socket(AddressFamily.Unix, SocketType.Stream, ProtocolType.Unspecified) { SendTimeout = 1500, ReceiveTimeout = 1500 };
            socket.Connect(new UnixDomainSocketEndPoint(path));
            using var stream = new NetworkStream(socket, ownsSocket: false);
            stream.Write(payload);
            using var response = new MemoryStream();
            byte[] buffer = new byte[4096];
            while (response.Length < MaxMessageBytes)
            {
                int count = stream.Read(buffer);
                if (count == 0) return null;
                int end = Array.IndexOf(buffer, (byte)'\n', 0, count);
                int append = end >= 0 ? end : count;
                if (response.Length + append > MaxMessageBytes) return null;
                response.Write(buffer, 0, append);
                if (end < 0) continue;
                var document = JsonDocument.Parse(response.ToArray());
                if (document.RootElement.TryGetProperty("ok", out var ok) && ok.ValueKind == JsonValueKind.True) return document;
                document.Dispose(); return null;
            }
        }
        catch (Exception error) when (error is IOException or SocketException or JsonException or ArgumentException) { }
        return null;
    }
}
