using System;
using System.Collections.Generic;
using System.Linq;
using System.Threading;
using System.Threading.Tasks;
using Tmds.DBus.Protocol;
using Xenko.Core.Mathematics;

namespace VDStreamer.Linux.Capture;

// GNOME session capture. Mutter's compositor-owned API does not use a portal picker.
// This optional backend is version-specific; the standard portal remains available.
internal sealed class MutterScreenCast : IAsyncDisposable
{
    private const string Bus = "org.gnome.Mutter.ScreenCast";
    private const string Root = "/org/gnome/Mutter/ScreenCast";
    private const string SessionInterface = "org.gnome.Mutter.ScreenCast.Session";
    private readonly DBusConnection _connection;
    private string _session;
    private readonly List<IDisposable> _watches = new();
    public IReadOnlyList<MonitorInfo> Streams { get; private set; } = Array.Empty<MonitorInfo>();

    private MutterScreenCast(DBusConnection connection) => _connection = connection;

    public static async Task<MutterScreenCast> StartAsync(bool embedCursor, CancellationToken ct)
    {
        var connection = new DBusConnection(DBusAddress.Session);
        await connection.ConnectAsync().ConfigureAwait(false);
        var capture = new MutterScreenCast(connection);
        try
        {
            capture._session = await connection.CallMethodAsync(
                Call(connection, Root, Bus, "CreateSession", null, new()),
                static (Message message, object _) => message.GetBodyReader().ReadObjectPathAsString(), null).ConfigureAwait(false);
            List<MonitorInfo> displays = await GetDisplaysAsync(connection).ConfigureAwait(false);
            if (displays.Count == 0) throw new InvalidOperationException("GNOME has no active monitors");
            var tasks = new List<Task<uint>>();
            foreach (MonitorInfo display in displays)
            {
                var options = new Dictionary<string, VariantValue>
                {
                    ["cursor-mode"] = VariantValue.UInt32(embedCursor ? 1u : 0u),
                    ["is-recording"] = VariantValue.Bool(true),
                };
                string path = await connection.CallMethodAsync(
                    Call(connection, capture._session, SessionInterface, "RecordMonitor", display.Id, options),
                    static (Message message, object _) => message.GetBodyReader().ReadObjectPathAsString(), null).ConfigureAwait(false);
                var ready = new TaskCompletionSource<uint>(TaskCreationOptions.RunContinuationsAsynchronously);
#pragma warning disable CS0618
                IDisposable watch = await connection.AddMatchAsync(
                    new MatchRule { Type = MessageType.Signal, Interface = "org.gnome.Mutter.ScreenCast.Stream", Member = "PipeWireStreamAdded", Path = path },
                    static (Message message, object _) => message.GetBodyReader().ReadUInt32(),
                    (Exception error, uint node, object readerState, object handlerState) =>
                    {
                        if (error != null) ready.TrySetException(error); else ready.TrySetResult(node);
                    }, ObserverFlags.None, null, null, true).ConfigureAwait(false);
#pragma warning restore CS0618
                capture._watches.Add(watch);
                tasks.Add(ready.Task);
            }
            await connection.CallMethodAsync(Call(connection, capture._session, SessionInterface, "Start", null, null)).ConfigureAwait(false);
            uint[] nodes = await Task.WhenAll(tasks).WaitAsync(ct).ConfigureAwait(false);
            capture.Streams = displays.Select((display, index) => new MonitorInfo(display.Id, display.Name, display.Bounds,
                display.DisplayFrequency, display.IsPrimary, CaptureKind.Mutter)
            { PipeWireNode = nodes[index] }).ToArray();
            return capture;
        }
        catch { await capture.DisposeAsync().ConfigureAwait(false); throw; }
    }

    private static async Task<List<MonitorInfo>> GetDisplaysAsync(DBusConnection connection) =>
        await connection.CallMethodAsync(DisplayCall(connection), static (Message message, object _) => ReadDisplays(message), null).ConfigureAwait(false);

    private static List<MonitorInfo> ReadDisplays(Message message)
    {
        Reader reader = message.GetBodyReader();
        reader.ReadUInt32();
        var modes = new Dictionary<string, (int Width, int Height, int Rate)>();
        var physical = reader.ReadArrayStart(DBusType.Struct);
        while (reader.HasNext(physical))
        {
            reader.AlignStruct(); reader.AlignStruct();
            string connector = reader.ReadString(); reader.ReadString(); reader.ReadString(); reader.ReadString();
            var modeArray = reader.ReadArrayStart(DBusType.Struct);
            while (reader.HasNext(modeArray))
            {
                reader.AlignStruct(); reader.ReadString();
                int width = reader.ReadInt32(), height = reader.ReadInt32();
                double rate = reader.ReadDouble(); reader.ReadDouble(); reader.ReadArrayOfDouble();
                var properties = reader.ReadDictionaryOfStringToVariantValue();
                if (properties.TryGetValue("is-current", out VariantValue current) && current.GetBool())
                    modes[connector] = (width, height, (int)Math.Round(rate));
            }
            reader.ReadDictionaryOfStringToVariantValue();
        }
        var displays = new List<MonitorInfo>();
        var logical = reader.ReadArrayStart(DBusType.Struct);
        while (reader.HasNext(logical))
        {
            reader.AlignStruct();
            int x = reader.ReadInt32(), y = reader.ReadInt32(); double scale = reader.ReadDouble();
            uint transform = reader.ReadUInt32(); bool primary = reader.ReadBool();
            var connectors = reader.ReadArrayStart(DBusType.Struct);
            var names = new List<string>();
            while (reader.HasNext(connectors))
            {
                reader.AlignStruct(); names.Add(reader.ReadString()); reader.ReadString(); reader.ReadString(); reader.ReadString();
            }
            reader.ReadDictionaryOfStringToVariantValue();
            // Mirrored outputs share a logical monitor: record a single representative.
            string name = names.FirstOrDefault(modes.ContainsKey);
            if (name == null) continue;
            var mode = modes[name];
            int width = mode.Width, height = mode.Height;
            if ((transform & 1u) != 0) (width, height) = (height, width);
            width = (int)Math.Round(width / Math.Max(scale, .1));
            height = (int)Math.Round(height / Math.Max(scale, .1));
            displays.Add(new MonitorInfo(name, name + (primary ? " (primary)" : ""), new Rectangle(x, y, width, height), mode.Rate, primary, CaptureKind.Mutter));
        }
        return displays.OrderByDescending(d => d.IsPrimary).ThenBy(d => d.Bounds.X).ToList();
    }

    private static MessageBuffer DisplayCall(DBusConnection connection)
    {
        using MessageWriter writer = connection.GetMessageWriter();
        writer.WriteMethodCallHeader("org.gnome.Mutter.DisplayConfig", "/org/gnome/Mutter/DisplayConfig", "org.gnome.Mutter.DisplayConfig", "GetCurrentState", null, MessageFlags.None);
        return writer.CreateMessage();
    }

    private static MessageBuffer Call(DBusConnection connection, string path, string iface, string method, string connector, Dictionary<string, VariantValue> options)
    {
        using MessageWriter writer = connection.GetMessageWriter();
        string signature = options == null ? null : connector == null ? "a{sv}" : "sa{sv}";
        writer.WriteMethodCallHeader(Bus, path, iface, method, signature, MessageFlags.None);
        if (connector != null) writer.WriteString(connector);
        if (options != null) writer.WriteDictionary(options);
        return writer.CreateMessage();
    }

    public async ValueTask DisposeAsync()
    {
        try
        {
            if (_session != null) await _connection.CallMethodAsync(Call(_connection, _session, SessionInterface, "Stop", null, null)).ConfigureAwait(false);
        }
        catch { }
        foreach (IDisposable watch in _watches) watch.Dispose();
        _connection.Dispose();
    }
}
