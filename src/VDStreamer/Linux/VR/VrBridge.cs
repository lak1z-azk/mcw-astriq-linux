using System;
using System.Collections.Concurrent;
using System.Diagnostics;
using System.IO;
using System.Net.Sockets;
using System.Reflection;
using System.Runtime.InteropServices;
using System.Threading;
using NLog;
using VDStreamer.Linux.Video;
using VDStreamer.Streamer;
using VDStreamer.Vendor;
using VirtualDesktop.Core;
using VirtualDesktop.Interfaces;
using VirtualDesktop.Mobile;
using VirtualDesktop.Net;
using Xenko.Core.Mathematics;
using Xenko.VR;

namespace VDStreamer.Linux.VR;

// Local, same-user transport. The existing authenticated VD channels remain
// responsible for all headset communication; no second network server is opened.
internal static class VrBridge
{
    private static readonly Logger Logger = LogManager.GetLogger("VrBridge");
    private static readonly FieldInfo HeadTracked = typeof(HeadsetPose).GetField("_tracked", BindingFlags.Instance | BindingFlags.NonPublic);
    private static readonly FieldInfo HeadMounted = typeof(HeadsetPose).GetField("_mounted", BindingFlags.Instance | BindingFlags.NonPublic);
    private static readonly object Gate = new();
    private static Socket _tracking, _listener, _client, _control;
    private static Thread _receiver, _controlThread;
    private static Process _captureHelper;
    private static VrEncodingWorker _activeEncoder;
    private static Socket _videoSocket;
    private static int _previousSendTimeout;
    private static long _launchTimestamp;
    private static volatile bool _loadingVR, _desktopVideoSuspended;
    private static volatile bool _stopping, _launchRequested;
    private static long _packets, _trackedPackets, _rawFrames, _encodedFrames, _lastTracking, _lastFrame;
    private static string _error;
    private static long _rateStart, _rateFrames;
    private static double _encodedFps;
    private static long _nextVideoStats;
    private static double _writeMs, _maxWriteMs;
    private static int _writeSamples;
    private static bool _headTracked;
    private static bool _gpuEncoding;
    private static long _rawPixelBytesReceived;
    private static int _formatNeedsAnnouncement = 1;
    private static long _nextTracking, _lastDriverReady, _sentTracking;
    private static float _headNorm, _floorOffset, _headStageY;
    private static string _sendError;
    private static long _lastCapabilities;
    private static int _capabilitiesType = -1;
    public static string DirectoryPath => Environment.GetEnvironmentVariable("VDSTREAMER_VR_IPC_DIR") ?? Path.Combine(Paths.DataDir, "ipc");
    public static bool CaptureHelperRunning { get { try { return _captureHelper != null && !_captureHelper.HasExited; } catch (InvalidOperationException) { return false; } } }
    public static bool DesktopInputSuspended => Enabled && _loadingVR && Fresh(_launchTimestamp, 20);
    public static bool DesktopVideoSuspended => _desktopVideoSuspended;
    public static bool Enabled => SettingsBase<StreamerSettings>.Default.SteamVRBridgeEnabled;
    [DllImport("libc")] private static extern uint getuid();
    public static object Status => new
    {
        enabled = Enabled,
        desktopVideoSuspended = DesktopVideoSuspended,
        captureHelperRunning = CaptureHelperRunning,
        desktopInputSuspended = DesktopInputSuspended,
        driverReady = Fresh(_lastDriverReady, 2),
        trackingDatagramsSent = Interlocked.Read(ref _sentTracking),
        headQuaternionNorm = _headNorm,
        trackingSendError = _sendError,
        trackingPackets = Interlocked.Read(ref _packets),
        trackedPackets = Interlocked.Read(ref _trackedPackets),
        headTracked = _headTracked && Fresh(_lastTracking, 1),
        rawFrames = Interlocked.Read(ref _rawFrames),
        encodedFrames = Interlocked.Read(ref _encodedFrames),
        floorOffsetMeters = Math.Round(_floorOffset, 3),
        headHeightMeters = Math.Round(_headStageY, 3),
        cpuPixelBytesReceived = Interlocked.Read(ref _rawPixelBytesReceived),
        gpuEncoding = _gpuEncoding,
        hapticEvents = VrHaptics.Events,
        videoActive = Fresh(_lastFrame, 2),
        encodedFps = Fresh(_lastFrame, 2) ? Math.Round(_encodedFps, 1) : 0,
        error = _error,
    };
    private static bool Fresh(long ticks, double seconds) => ticks > 0 && Stopwatch.GetElapsedTime(ticks).TotalSeconds < seconds;
    public static void Start()
    {
        if (!Enabled || _receiver != null) return;
        Directory.CreateDirectory(DirectoryPath);
        File.SetUnixFileMode(DirectoryPath, UnixFileMode.UserRead | UnixFileMode.UserWrite | UnixFileMode.UserExecute);
        _stopping = false;
        _tracking = new Socket(AddressFamily.Unix, SocketType.Dgram, ProtocolType.Unspecified) { Blocking = false };
        string path = Path.Combine(DirectoryPath, "frames.sock");
        File.Delete(path);
        _listener = new Socket(AddressFamily.Unix, SocketType.Stream, ProtocolType.Unspecified);
        _listener.Bind(new UnixDomainSocketEndPoint(path));
        File.SetUnixFileMode(path, UnixFileMode.UserRead | UnixFileMode.UserWrite);
        _listener.Listen(1);
        StartCaptureHelper();
        string control = Path.Combine(DirectoryPath, "control.sock"); File.Delete(control);
        _control = new Socket(AddressFamily.Unix, SocketType.Dgram, ProtocolType.Unspecified) { ReceiveTimeout = 500 };
        _control.Bind(new UnixDomainSocketEndPoint(control));
        File.SetUnixFileMode(control, UnixFileMode.UserRead | UnixFileMode.UserWrite);
        _controlThread = new Thread(ControlLoop) { Name = "SteamVR driver readiness", IsBackground = true }; _controlThread.Start();
        _receiver = new Thread(ReceiveFrames) { Name = "SteamVR frame receiver", IsBackground = true };
        _receiver.Start();
    }
    public static void SourceChanged() { Interlocked.Exchange(ref _formatNeedsAnnouncement, 1); if (SettingsBase<SharedStreamerSettings>.Default.StreamingSource != StreamingSource.VR) VrHaptics.Clear(); }
    public static void RequestLaunch() { if (Enabled) { Start(); _launchRequested = true; _loadingVR = true; Interlocked.Exchange(ref _launchTimestamp, Stopwatch.GetTimestamp()); } }
    public static void Stop()
    {
        _stopping = true; VrHaptics.Clear();
        _activeEncoder?.Abort();
        _client?.Dispose(); _listener?.Dispose(); _tracking?.Dispose(); _control?.Dispose();
        _receiver?.Join(4000); _receiver = null; _controlThread?.Join(2000); _controlThread = null;
        if (_captureHelper != null)
        {
            if (!_captureHelper.HasExited) { kill(_captureHelper.Id, 15); if (!_captureHelper.WaitForExit(2000)) _captureHelper.Kill(); }
            _captureHelper.Dispose(); _captureHelper = null;
        }
        if (Directory.Exists(DirectoryPath))
        {
            File.Delete(Path.Combine(DirectoryPath, "frames.sock"));
            File.Delete(Path.Combine(DirectoryPath, "control.sock"));
        }
        if (SettingsBase<SharedStreamerSettings>.Default.HasVR) SettingsBase<SharedStreamerSettings>.Default.HasVR = false;
    }
    // Diagnostics: VDSTREAMER_VR_TRACE=1 writes tracking arrivals and pair sends (monotonic µs,
    // same clock as the driver trace) to logs/vr-backend-trace.csv. Bounded to 20000 rows.
    private static readonly object _traceLock = new();
    private static StreamWriter _trace = Environment.GetEnvironmentVariable("VDSTREAMER_VR_TRACE") == "1" ? OpenTrace() : null;
    private static int _traceRows;
    private static StreamWriter OpenTrace()
    {
        string dir = Path.Combine(Path.GetDirectoryName(DirectoryPath) ?? ".", "logs"); Directory.CreateDirectory(dir);
        var w = new StreamWriter(Path.Combine(dir, "vr-backend-trace.csv"), false); w.WriteLine("t_us,kind,frame_index,client_latency_ms,forwarded"); return w;
    }
    private static void Trace(string kind, int index, float latency, bool forwarded)
    {
        if (_trace == null) return;
        long t = (long)(Stopwatch.GetTimestamp() * (1_000_000.0 / Stopwatch.Frequency));
        lock (_traceLock)
        {
            if (_trace == null) return;
            _trace.WriteLine($"{t},{kind},{index},{latency * 1000:F2},{(forwarded ? 1 : 0)}");
            if (++_traceRows % 240 == 0) _trace.Flush();
            if (_traceRows >= 20000) { _trace.Dispose(); _trace = null; }
        }
    }
    public static void Observe(ref FrameData frame)
    {
        Interlocked.Increment(ref _packets);
        ref HeadsetPose h = ref frame.DeviceState.HeadsetPose;
        float norm = h.Orientation.LengthSquared(); _headNorm = norm;
        bool tracked = Convert.ToByte(HeadTracked?.GetValue(h) ?? (byte)0) != 0 && norm > .8f && norm < 1.2f;
        _floorOffset = float.IsFinite(frame.FloorHeight) ? frame.FloorHeight : 0; _headStageY = float.IsFinite(h.Position.Y) ? h.Position.Y + _floorOffset : 0;
        _headTracked = tracked; Interlocked.Exchange(ref _lastTracking, Stopwatch.GetTimestamp());
        if (tracked) Interlocked.Increment(ref _trackedPackets);
        if (!Enabled || _tracking == null || !SettingsBase<DynamicSettings>.Default.IsConnected) return;
        long now = Stopwatch.GetTimestamp();
        if (now < _nextTracking) { Trace("arrive", frame.FrameIndex, frame.Latency, false); return; }
        Trace("arrive", frame.FrameIndex, frame.Latency, true);
        _nextTracking = now + Stopwatch.Frequency / 144;
        var mobile = SettingsBase<SharedMobileSettings>.Default;
        // Never substitute a guessed headset projection or tracking pose.
        if (mobile.FovLeft.IsEmpty() || mobile.FovRight.IsEmpty() || mobile.IPD < .04f || mobile.IPD > .09f) return;
        try
        {
            var endpoint = new UnixDomainSocketEndPoint(Path.Combine(DirectoryPath, "tracking.sock"));
            int headsetType = (int)mobile.HmdType;
            if (headsetType >= 0 && (headsetType != _capabilitiesType || !Fresh(_lastCapabilities, 1)))
            {
                Span<byte> info = stackalloc byte[12];
                System.Buffers.Binary.BinaryPrimitives.WriteUInt32LittleEndian(info, 0x49444456u);
                System.Buffers.Binary.BinaryPrimitives.WriteUInt32LittleEndian(info[4..], 1);
                System.Buffers.Binary.BinaryPrimitives.WriteInt32LittleEndian(info[8..], headsetType);
                _tracking.SendTo(info, SocketFlags.None, endpoint);
                _capabilitiesType = headsetType; _lastCapabilities = now;
            }
            using var stream = new MemoryStream(276);
            using var writer = new BinaryWriter(stream);
            writer.Write(0x52564456u); writer.Write(1u); writer.Write(frame.FrameIndex);
            writer.Write(1200); writer.Write(1200); writer.Write(Math.Clamp(mobile.VRFramerate, 30, 144));
            writer.Write(mobile.IPD); writer.Write(frame.FloorHeight);
            WriteFov(writer, mobile.FovLeft); WriteFov(writer, mobile.FovRight);
            WritePose(writer, h.Orientation, h.Position, h.Velocity, h.AngularVelocity, tracked);
            var l = frame.DeviceState.LeftControllerPose; var r = frame.DeviceState.RightControllerPose;
            WritePose(writer, l.Orientation, l.Position, l.Velocity, l.AngularVelocity, (l.Tracked & ControllerTrackedFlags.Tracked) != 0);
            WritePose(writer, r.Orientation, r.Position, r.Velocity, r.AngularVelocity, (r.Tracked & ControllerTrackedFlags.Tracked) != 0);
            var input = frame.InputState.ControllerState;
            writer.Write((uint)(ushort)input.ButtonsPressed); writer.Write((uint)(ushort)input.Touches);
            writer.Write(input.LeftTrigger / 255f); writer.Write(input.RightTrigger / 255f);
            writer.Write(input.LeftGrip / 255f); writer.Write(input.RightGrip / 255f);
            writer.Write(Math.Clamp(input.LeftThumbX / 32767f, -1f, 1f)); writer.Write(Math.Clamp(input.LeftThumbY / 32767f, -1f, 1f));
            writer.Write(Math.Clamp(input.RightThumbX / 32767f, -1f, 1f)); writer.Write(Math.Clamp(input.RightThumbY / 32767f, -1f, 1f));
            writer.Write(Convert.ToByte(HeadMounted?.GetValue(h) ?? (byte)0) != 0 ? 1u : 0u);
            if (stream.Length != 276) throw new InvalidDataException("Tracking protocol size mismatch");
            _tracking.SendTo(stream.GetBuffer(), 0, 276, SocketFlags.None, endpoint);
            Interlocked.Increment(ref _sentTracking); _sendError = null;
        }
        catch (SocketException ex) { _sendError = ex.SocketErrorCode.ToString(); }
        catch (ObjectDisposedException) { }
        catch (Exception ex) { _error = ex.Message; }
    }
    [DllImport("libc")] private static extern int kill(int pid, int signal);
    private static void StartCaptureHelper()
    {
        string helper = Environment.GetEnvironmentVariable("VDSTREAMER_VR_CAPTURE_HELPER") ?? Path.Combine(AppContext.BaseDirectory, "vdvr-capture-helper");
        if (!File.Exists(helper)) { _error = "VR capture helper is missing"; return; }
        try
        {
            var start = new ProcessStartInfo(helper) { UseShellExecute = false, RedirectStandardOutput = true, RedirectStandardError = true };
            start.Environment["VDSTREAMER_VR_IPC_DIR"] = DirectoryPath;
            start.Environment.Remove("LD_PRELOAD"); start.Environment.Remove("LD_LIBRARY_PATH");
            start.Environment.Remove("VK_INSTANCE_LAYERS"); start.Environment["VK_LOADER_LAYERS_DISABLE"] = "*validation*";
            _captureHelper = new Process { StartInfo = start };
            _captureHelper.OutputDataReceived += (_, e) => { if (!string.IsNullOrEmpty(e.Data)) Logger.Info(e.Data); };
            _captureHelper.ErrorDataReceived += (_, e) => { if (!string.IsNullOrEmpty(e.Data)) { _error = e.Data; Logger.Warn(e.Data); } };
            _captureHelper.Start(); _captureHelper.BeginOutputReadLine(); _captureHelper.BeginErrorReadLine();
        }
        catch (Exception ex) { _error = ex.Message; _captureHelper?.Dispose(); _captureHelper = null; }
    }
    private static void ControlLoop()
    {
        var message = new byte[32];
        while (!_stopping)
        {
            try
            {
                int n = _control.Receive(message);
                if (n == 24 && Enabled && SettingsBase<DynamicSettings>.Default.IsConnected && SettingsBase<SharedStreamerSettings>.Default.StreamingSource == StreamingSource.VR)
                    VrHaptics.Receive(message.AsSpan(0, n).ToArray());
                if (n == 12 && BitConverter.ToUInt32(message, 0) == 0x54434456 && BitConverter.ToUInt32(message, 4) == 1 && BitConverter.ToUInt32(message, 8) == 1)
                    Interlocked.Exchange(ref _lastDriverReady, Stopwatch.GetTimestamp());
            }
            catch (SocketException) { }
            catch (ObjectDisposedException) { break; }
            if (_stopping) break;
            bool ready = Enabled && _launchRequested && CaptureHelperRunning && SettingsBase<DynamicSettings>.Default.IsConnected && Fresh(_lastDriverReady, 2);
            if (SettingsBase<SharedStreamerSettings>.Default.HasVR != ready)
                StreamerManager.InvokeAsync(() =>
                {
                    // HasVR requests tracking in the stock Quest client. It
                    // denotes a real loaded driver, not an encoded video frame.
                    SettingsBase<SharedStreamerSettings>.Default.HasVR = ready;
                    if (!ready && SettingsBase<SharedStreamerSettings>.Default.StreamingSource == StreamingSource.VR)
                        SettingsBase<SharedStreamerSettings>.Default.StreamingSource = StreamingSource.Desktop;
                });
        }
    }
    private static void WriteFov(BinaryWriter w, FovPort f) { w.Write(f.UpTan); w.Write(f.DownTan); w.Write(f.LeftTan); w.Write(f.RightTan); }
    private static void WritePose(BinaryWriter w, Quaternion q, Vector3 p, Vector3 v, Vector3 a, bool tracked)
    {
        w.Write(q.X); w.Write(q.Y); w.Write(q.Z); w.Write(q.W);
        w.Write(p.X); w.Write(p.Y); w.Write(p.Z); w.Write(v.X); w.Write(v.Y); w.Write(v.Z); w.Write(a.X); w.Write(a.Y); w.Write(a.Z); w.Write(tracked ? 1u : 0u);
    }
    private static void RestoreVideoSocket()
    {
        Socket socket = Interlocked.Exchange(ref _videoSocket, null);
        try { if (socket != null) socket.SendTimeout = _previousSendTimeout; }
        catch (SocketException) { }
        catch (ObjectDisposedException) { }
    }
    private static void ReceiveFrames()
    {
        while (!_stopping)
        {
            VrEncodingWorker encoder = null;
            try
            {
                using Socket client = _listener.Accept(); _client = client; client.ReceiveTimeout = 3000;
                using var stream = new NetworkStream(client, ownsSocket: false);
                var header = new byte[88]; var discard = new byte[64 * 1024];
                while (!_stopping)
                {
                    if (!client.Poll(500_000, SelectMode.SelectRead)) continue;
                    stream.ReadExactly(header);
                    uint kind = BitConverter.ToUInt32(header, 0);
                    bool direct = kind == 0x57465656 || kind == 0x45465656;
                    if (direct) BitConverter.GetBytes(0x52465656u).CopyTo(header, 0);
                    var frame = VrFrame.Parse(header);
                    bool eligible = Enabled && SettingsBase<DynamicSettings>.Default.IsConnected && _headTracked && Fresh(_lastTracking, 1);
                    bool wantsVideo = _launchRequested && (_loadingVR || SettingsBase<SharedStreamerSettings>.Default.StreamingSource == StreamingSource.VR);
                    int rate = Math.Clamp(SettingsBase<SharedMobileSettings>.Default.VRFramerate, 30, 144);
                    if (kind == 0x57465656)
                    {
                        if (eligible && wantsVideo) SuspendDesktopVideo();
                        else ResumeDesktopVideo();
                        WriteGpuAck(stream, eligible && wantsVideo ? rate : 0);
                        _gpuEncoding = eligible && wantsVideo;
                        continue;
                    }
                    if (kind == 0x45465656)
                    {
                        var sizes = new byte[8]; stream.ReadExactly(sizes);
                        int leftSize = BitConverter.ToInt32(sizes, 0), rightSize = BitConverter.ToInt32(sizes, 4);
                        if (leftSize < 1 || rightSize < 1 || leftSize > 8 * 1024 * 1024 || rightSize > 8 * 1024 * 1024) throw new InvalidDataException("Invalid GPU encoded eye sizes");
                        var left = new byte[leftSize]; var right = new byte[rightSize]; stream.ReadExactly(left); stream.ReadExactly(right);
                        if (eligible && wantsVideo)
                        {
                            SuspendDesktopVideo(); Interlocked.Increment(ref _rawFrames);
                            left = ConvertGpuNal(left); right = ConvertGpuNal(right);
                            EncodedStereo(frame, rate, left, right, SettingsBase<SharedStreamerSettings>.Default.StreamingSource != StreamingSource.VR);
                        }
                        else ResumeDesktopVideo();
                        WriteGpuAck(stream, eligible && wantsVideo ? rate : 0);
                        continue;
                    }
                    Interlocked.Add(ref _rawPixelBytesReceived, frame.Bytes);
                    if (!eligible || !wantsVideo)
                    {
                        int remaining = frame.Bytes;
                        while (remaining > 0) { int count = Math.Min(remaining, discard.Length); stream.ReadExactly(discard.AsSpan(0, count)); remaining -= count; }
                        encoder?.Dispose(); encoder = null; _activeEncoder = null; ResumeDesktopVideo(); continue;
                    }
                    Interlocked.Increment(ref _rawFrames);
                    if (encoder == null)
                    {
                        SuspendDesktopVideo();
                        encoder = new VrEncodingWorker(rate, SettingsBase<SharedMobileSettings>.Default.UseAnnexB); _activeEncoder = encoder;
                    }
                    encoder.ReadAndPush(frame, stream);
                }
            }
            catch (Exception ex) { if (!_stopping) { _error = encoder?.FailureReason ?? (ex is EndOfStreamException && _error != null ? _error : ex.Message); _loadingVR = false; _launchRequested = false; Logger.Debug(ex, "SteamVR frame stream ended"); } }
            finally
            {
                encoder?.Dispose(); _activeEncoder = null; _client = null; _gpuEncoding = false;
                RestoreVideoSocket();
                // Resume desktop only after the VR GPU session is retired.
                _desktopVideoSuspended = false;
                if (!_stopping) StreamerManager.InvokeAsync(() =>
                {
                    if (SettingsBase<SharedStreamerSettings>.Default.StreamingSource == StreamingSource.VR)
                        SettingsBase<SharedStreamerSettings>.Default.StreamingSource = StreamingSource.Desktop;
                });
            }
        }
    }
    private static int _keyFrameRequested;
    // Client ForceKeyFrame (decoder lost sync). The GPU helper no longer emits an IDR every second.
    public static void RequestKeyFrame() => Interlocked.Exchange(ref _keyFrameRequested, 1);
    private static void WriteGpuAck(Stream stream, int fps)
    {
        if (fps > 0 && Interlocked.Exchange(ref _keyFrameRequested, 0) == 1) fps |= 0x10000;
        Span<byte> data = stackalloc byte[8]; System.Buffers.Binary.BinaryPrimitives.WriteUInt32LittleEndian(data, 0x4b434156u); System.Buffers.Binary.BinaryPrimitives.WriteInt32LittleEndian(data[4..], fps); stream.Write(data);
    }
    private static byte[] ConvertGpuNal(byte[] annexB)
    {
        byte[] output = new byte[NalWriter.MaxOutputSize(annexB.Length)];
        int size = NalWriter.Write(annexB, output, SettingsBase<SharedMobileSettings>.Default.UseAnnexB, false);
        if (size < 1) throw new InvalidDataException("GPU output contained no H264 access unit");
        return output.AsSpan(0, size).ToArray();
    }
    private static void ResumeDesktopVideo() { RestoreVideoSocket(); _desktopVideoSuspended = false; }
    private static void SuspendDesktopVideo()
    {
        if (_desktopVideoSuspended) return;
        _desktopVideoSuspended = true; _rateStart = 0; _encodedFps = 0;
        _nextVideoStats = Stopwatch.GetTimestamp() + Stopwatch.Frequency * 5; _writeMs = _maxWriteMs = 0; _writeSamples = 0;
        _videoSocket = SocketTuning.GetSocket(ConnectionManager.VideoClient);
        if (_videoSocket != null) { _previousSendTimeout = _videoSocket.SendTimeout; _videoSocket.SendTimeout = 2500; }
        StreamerManager.InvokeAsync(() => StreamerManager.DesktopStreamer?.ReleaseStreams()).GetAwaiter().GetResult();
    }
    public static void ReportEncodingFailure(string message) { _error = message; }
    internal static unsafe bool EncodedStereo(VrFrame frame, int fps, byte[] leftData, byte[] rightData, bool first)
    {
        if (!Enabled || !SettingsBase<DynamicSettings>.Default.IsConnected || !_headTracked || !Fresh(_lastTracking, 1)) return false;
        if (first) StreamerManager.InvokeAsync(() => { if (_launchRequested) SettingsBase<SharedStreamerSettings>.Default.StreamingSource = StreamingSource.VR; }).GetAwaiter().GetResult();
        if (SettingsBase<SharedStreamerSettings>.Default.StreamingSource != StreamingSource.VR) return false;
        int eyeWidth = (frame.Width / 2 * 2 / 3) & ~1, eyeHeight = (frame.Height * 2 / 3) & ~1;
        if (Interlocked.Exchange(ref _formatNeedsAnnouncement, 0) == 1)
        {
            var format = new VideoFormat(StreamingSource.VR, VideoCodec.H264, fps, new Size2(eyeWidth, eyeHeight), 0)
            {
                StreamCount = 2,
                Bounds = new Rectangle(0, 0, frame.Width / 2, frame.Height),
                SecondaryFrameSize = new Size2(eyeWidth, eyeHeight),
                SecondaryBounds = new Rectangle(0, 0, frame.Width / 2, frame.Height),
            };
            ConnectionManager.VideoClient.WriteVideoFormat(ref format, SettingsBase<SharedMobileSettings>.Default.HmdType < HmdType.PicoSpacePro);
            SettingsBase<SharedStreamerSettings>.Default.ActiveCodec = VideoCodec.H264;
        }
        long timestamp = (long)(Stopwatch.GetTimestamp() * (1_000_000.0 / Stopwatch.Frequency));
        var leftHaptic = new HapticVibration { Amplitude = VrHaptics.Current(0) }; var rightHaptic = new HapticVibration { Amplitude = VrHaptics.Current(1) };
        var metadata = new FrameMetadata(timestamp, frame.FrameIndex, StreamingSource.VR, ref leftHaptic, ref rightHaptic)
        {
            DataSize = leftData.Length,
            RenderPose = frame.RenderPose,
            RenderResolution = new Size2(frame.Width / 2, frame.Height),
        };
        var rightHeader = new SliceHeader(timestamp, 1, rightData.Length);
        long writeStart = Stopwatch.GetTimestamp();
        fixed (byte* left = leftData, right = rightData)
        {
            ConnectionManager.VideoClient.WriteFrame(ref metadata, (nint)left, false);
            ConnectionManager.VideoClient.WriteSlice(ref rightHeader, (nint)right, false);
            if (!ConnectionManager.VideoClient.Connected) throw new IOException("VD stereo video connection stopped while sending a pair");
        }
        double elapsedWrite = Stopwatch.GetElapsedTime(writeStart).TotalMilliseconds;
        _writeMs += elapsedWrite; _maxWriteMs = Math.Max(_maxWriteMs, elapsedWrite); _writeSamples++;
        Trace("send", frame.FrameIndex, 0, true);
        Interlocked.Increment(ref _encodedFrames); Interlocked.Exchange(ref _lastFrame, Stopwatch.GetTimestamp());
        long rateNow = Stopwatch.GetTimestamp();
        if (_rateStart == 0) { _rateStart = rateNow; _rateFrames = 0; }
        _rateFrames++;
        double interval = (rateNow - _rateStart) / (double)Stopwatch.Frequency;
        if (interval >= 1) { _encodedFps = _rateFrames / interval; _rateFrames = 0; _rateStart = rateNow; }
        _loadingVR = false; _error = null;
        if (rateNow >= _nextVideoStats)
        {
            Logger.Info($"VR stereo: {_encodedFps:F1} pairs/s, total {_encodedFrames}, video write {_writeMs / _writeSamples:F2} ms avg / {_maxWriteMs:F2} ms max, client SSW {SettingsBase<SharedMobileSettings>.Default.UseSpacewarp}, client refresh {SettingsBase<SharedMobileSettings>.Default.RefreshRate} Hz, VR fps {SettingsBase<SharedMobileSettings>.Default.VRFramerate}");
            _nextVideoStats = rateNow + Stopwatch.Frequency * 5; _writeMs = _maxWriteMs = 0; _writeSamples = 0;
        }
        return true;
    }

}

internal sealed class VrFrame
{
    public int Width, Height, FrameIndex, Bytes;
    public byte[] HeaderBytes;
    public RenderPose RenderPose;
    public static VrFrame Parse(byte[] bytes)
    {
        using var r = new BinaryReader(new MemoryStream(bytes));
        if (r.ReadUInt32() != 0x52465656 || r.ReadUInt32() != 1) throw new InvalidDataException("Unsupported VR frame protocol");
        var frame = new VrFrame { HeaderBytes = (byte[])bytes.Clone(), Width = r.ReadInt32(), Height = r.ReadInt32(), FrameIndex = r.ReadInt32(), Bytes = r.ReadInt32() };
        if (frame.Width < 128 || frame.Width > 8192 || frame.Height < 64 || frame.Height > 4096 || (frame.Width & 1) != 0 || frame.Bytes != checked(frame.Width * frame.Height * 4) || frame.Bytes > 64 * 1024 * 1024 || frame.FrameIndex < 0) throw new InvalidDataException("Invalid VR frame dimensions");
        var q = new Quaternion(r.ReadSingle(), r.ReadSingle(), r.ReadSingle(), r.ReadSingle());
        var p = new Vector3(r.ReadSingle(), r.ReadSingle(), r.ReadSingle()); float ipd = r.ReadSingle();
        if (!float.IsFinite(q.LengthSquared()) || q.LengthSquared() < .8f || q.LengthSquared() > 1.2f || !float.IsFinite(p.X) || !float.IsFinite(p.Y) || !float.IsFinite(p.Z) || !float.IsFinite(ipd) || ipd < .04f || ipd > .09f) throw new InvalidDataException("Invalid VR render pose");
        var f = new float[8]; for (int i = 0; i < 8; i++) { f[i] = r.ReadSingle(); if (!float.IsFinite(f[i]) || f[i] <= 0 || f[i] > 10) throw new InvalidDataException("Invalid eye projection"); }
        // Diagnostics only: scale the FOV reported back to the client (rendering is unchanged).
        if (float.TryParse(Environment.GetEnvironmentVariable("VDSTREAMER_VR_RENDERPOSE_FOV_SCALE"), System.Globalization.NumberStyles.Float, System.Globalization.CultureInfo.InvariantCulture, out float fovScale) && fovScale > .3f && fovScale < 2f) for (int i = 0; i < 8; i++) f[i] *= fovScale;
        Vector3 offset = Vector3.Transform(new Vector3(ipd / 2, 0, 0), q);
        frame.RenderPose = new RenderPose
        {
            HasValidPose = true,
            LeftEyeRendered = true,
            RightEyeRendered = true,
            LeftOrientationX = q.X,
            LeftOrientationY = q.Y,
            LeftOrientationZ = q.Z,
            LeftOrientationW = q.W,
            RightOrientationX = q.X,
            RightOrientationY = q.Y,
            RightOrientationZ = q.Z,
            RightOrientationW = q.W,
            LeftPositionX = p.X - offset.X,
            LeftPositionY = p.Y - offset.Y,
            LeftPositionZ = p.Z - offset.Z,
            RightPositionX = p.X + offset.X,
            RightPositionY = p.Y + offset.Y,
            RightPositionZ = p.Z + offset.Z,
            FovLeft = new FovPort { UpTan = f[0], DownTan = f[1], LeftTan = f[2], RightTan = f[3] },
            FovRight = new FovPort { UpTan = f[4], DownTan = f[5], LeftTan = f[6], RightTan = f[7] },
        };
        return frame;
    }
}

internal sealed class VrEncoder : IDisposable
{
    private IntPtr _pipeline, _source, _sink, _bus;
    private Thread _pull;
    private volatile bool _stopping;
    private readonly ConcurrentQueue<VrFrame> _metadata = new();
    private readonly int _width, _height, _fps;
    private readonly Func<VrFrame, int, byte[], int, bool, bool> _onEncoded;
    private bool _first = true;
    private readonly SemaphoreSlim _slots = new(3);
    private readonly CancellationTokenSource _cancel = new();
    public long EncodedCount;
    public string FailureReason;
    private byte[] _output = new byte[1 << 20];
    [DllImport("libgstreamer-1.0.so.0")] private static extern IntPtr gst_buffer_new_allocate(IntPtr allocator, nuint size, IntPtr parameters);
    [DllImport("libgstreamer-1.0.so.0")] private static extern nuint gst_buffer_fill(IntPtr buffer, nuint offset, byte[] source, nuint size);
    [DllImport("libgstapp-1.0.so.0")] private static extern int gst_app_src_push_buffer(IntPtr source, IntPtr buffer);
    public VrEncoder(int width, int height, int fps) : this(width, height, fps, -1, null) { }
    public VrEncoder(int width, int height, int fps, int eye, Func<VrFrame, int, byte[], int, bool, bool> onEncoded, bool packedEye = false)
    {
        _onEncoded = onEncoded ?? ((frame, rate, data, size, first) => false);
        _width = width; _height = height; _fps = fps;
        EncoderChoice encoder = EncoderCatalog.Select(SettingsBase<StreamerSettings>.Default.PreferredEncoder, false);
        string source = $"appsrc name=src is-live=true format=time do-timestamp=true block=true max-buffers=2 caps=video/x-raw,format=RGBA,width={width},height={height},framerate={fps}/1";
        if (eye >= 0) source += $" ! videocrop left={(eye == 1 ? width / 2 : 0)} right={(eye == 0 ? width / 2 : 0)}";
        // No leaky queue: each encoded AU must retain the exact submitted pose.
        string pipeline = EncoderCatalog.BuildPipeline(encoder, source, eye >= 0 ? width / 2 : width, height, fps, eye >= 0 || packedEye ? 40_000_000 : 80_000_000, false).Replace("leaky=downstream", "leaky=no");
        _pipeline = Gst.ParseLaunch(pipeline); _source = Gst.GetByName(_pipeline, "src"); _sink = Gst.GetByName(_pipeline, "sink"); _bus = Gst.gst_element_get_bus(_pipeline);
        if (!Gst.SetState(_pipeline, Gst.StatePlaying)) { Dispose(); throw new IOException("VR encoder could not start"); }
        _pull = new Thread(Pull) { Name = "VR encoder", IsBackground = true }; _pull.Start();
    }
    public void Push(VrFrame frame, byte[] pixels)
    {
        if (_stopping || frame.Width != _width || frame.Height != _height) throw new IOException("VR encoder size changed");
        // NVENC initialization can take longer than six arriving frames.
        // Backpressure keeps pose/frame pairing bounded; the helper drops only
        // its latest pending raw frame while initialization completes.
        if (!_slots.Wait(3000, _cancel.Token)) throw new IOException(FailureReason ?? "VR encoder produced no output for 3 seconds");
        IntPtr buffer = gst_buffer_new_allocate(IntPtr.Zero, (nuint)pixels.Length, IntPtr.Zero);
        if (buffer == IntPtr.Zero) throw new OutOfMemoryException();
        if (gst_buffer_fill(buffer, 0, pixels, (nuint)pixels.Length) != (nuint)pixels.Length) { Gst.gst_mini_object_unref(buffer); throw new IOException("VR buffer copy failed"); }
        _metadata.Enqueue(frame);
        if (gst_app_src_push_buffer(_source, buffer) != 0) throw new IOException("VR encoder rejected frame");
    }
    private unsafe void Pull()
    {
        try
        {
            while (!_stopping)
            {
                IntPtr sample = Gst.gst_app_sink_try_pull_sample(_sink, 100_000_000);
                if (sample == IntPtr.Zero) { string error = Gst.PopError(_bus, 0); if (error != null) throw new IOException(error); continue; }
                try
                {
                    IntPtr buffer = Gst.gst_sample_get_buffer(sample);
                    if (!Gst.gst_buffer_map(buffer, out Gst.MapInfo map, Gst.MapRead)) throw new IOException("VR encoded buffer unavailable");
                    try
                    {
                        if (!_metadata.TryDequeue(out VrFrame frame)) throw new IOException("VR pose/frame association lost");
                        _slots.Release();
                        int size = checked((int)map.Size); int needed = NalWriter.MaxOutputSize(size);
                        if (_output.Length < needed) _output = new byte[needed * 2];
                        int written = NalWriter.Write(new ReadOnlySpan<byte>((void*)map.Data, size), _output, SettingsBase<SharedMobileSettings>.Default.UseAnnexB, false);
                        if (written > 0) { Interlocked.Increment(ref EncodedCount); if (_onEncoded(frame, _fps, _output, written, _first)) _first = false; }
                    }
                    finally { Gst.gst_buffer_unmap(buffer, ref map); }
                }
                finally { Gst.gst_mini_object_unref(sample); }
            }
        }
        catch (Exception ex) { if (!_stopping) { _stopping = true; FailureReason = ex.Message; _cancel.Cancel(); LogManager.GetLogger("VrBridge").Error(ex, "VR encoder stopped"); } }
    }
    public void Dispose()
    {
        _stopping = true; _cancel.Cancel();
        if (_pipeline != IntPtr.Zero) Gst.SetState(_pipeline, Gst.StateNull);
        _pull?.Join(3000);
        foreach (IntPtr p in new[] { _source, _sink, _bus, _pipeline }) if (p != IntPtr.Zero) Gst.gst_object_unref(p);
        _source = _sink = _bus = _pipeline = IntPtr.Zero;
    }
}
