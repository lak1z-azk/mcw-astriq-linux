using System;
using System.Runtime.InteropServices;
using System.Threading;
using NLog;
using VDStreamer.Streamer;
using VirtualDesktop.Core;
using VirtualDesktop.Mobile;
using VirtualDesktop.Net;
using Xenko.VR;

namespace VDStreamer.Linux.Audio;

/// <summary>
/// Streams PC audio to the headset: 48 kHz 16-bit stereo PCM in 1152-byte samples, exactly like
/// the macOS AudioCapture (which records the "VirtualDesktopSpeakers" CoreAudio device).
/// </summary>
internal sealed unsafe class AudioCapture : IDisposable
{
    private const int SampleBytes = 1152;
    private static readonly Logger Logger = LogManager.GetLogger("AudioCapture");

    private readonly bool _isMauiDevice;
    private Thread _thread;
    private volatile bool _enabled;
    private volatile bool _disposed;
    private volatile bool _headsetOnlyRequested, _headsetOnlyActive;
    private long _bytesSent;
    private string _sourceDevice, _lastError;
    public object Status => new { enabled = _enabled, capturing = _thread?.IsAlive ?? false, sourceDevice = _sourceDevice, headsetOnlyRequested = _headsetOnlyRequested, headsetOnlyActive = _headsetOnlyActive, bytesSent = BytesSent, error = _lastError };

    public long BytesSent => Interlocked.Read(ref _bytesSent);
    // Own pinned buffer: the vendor BeginWriteSample() pointer aliases the client's write buffer,
    // which video-file playback can reallocate.
    private readonly byte[] _sample = GC.AllocateArray<byte>(SampleBytes, pinned: true);

    public AudioCapture()
    {
        _isMauiDevice = HmdResolutionTypeExtensions.IsMauiDevice(SettingsBase<SharedMobileSettings>.Default.HmdType);
        _headsetOnlyRequested = SettingsBase<StreamerSettings>.Default.HeadsetOnlyAudio;
        SettingsBase<StreamerSettings>.Default.HeadsetOnlyAudioChanged += OnHeadsetOnlyAudioChanged;
        SettingsBase<StreamerSettings>.Default.StreamAudioChanged += OnStreamAudioChanged;
        SetEnabled(SettingsBase<StreamerSettings>.Default.StreamAudio);
    }

    private void SetEnabled(bool value)
    {
        if (value == _enabled)
        {
            return;
        }
        _enabled = value;
        if (value)
        {
            _thread = new Thread(CaptureLoop) { Name = "Audio Capture", IsBackground = true, Priority = ThreadPriority.Highest };
            _thread.Start();
        }
        else
        {
            // Only the capture thread may dispose its PulseStream.
            // It normally exits after one 6 ms capture period.
            _thread?.Join(2000);
            _thread = null;
        }
    }

    private void CaptureLoop()
    {
        int silenceCount = 0;
        byte[] buffer = new byte[SampleBytes];
        PulseStream stream = null;
        void OpenCapture(bool headsetOnly)
        {
            string device = Pulse.EnableSpeakers(headsetOnly);
            stream = PulseStream.OpenRecord(device, 2, "Headset audio", SampleBytes);
            _headsetOnlyActive = headsetOnly;
            _sourceDevice = device;
            _lastError = null;
            Logger.Info("Capturing PC audio from " + device);
        }
        try
        {
            bool headsetOnly = _headsetOnlyRequested;
            OpenCapture(headsetOnly);
            NetAudioClient client = ConnectionManager.AudioClient;
            long chunks = 0, skippedNotReady = 0, skippedSilent = 0, droppedBytes = 0;
            var report = System.Diagnostics.Stopwatch.StartNew();
            while (_enabled && !_disposed)
            {
                if (headsetOnly != _headsetOnlyRequested)
                {
                    // Reopen just the local recording device on its owner thread. The headset
                    // connection, vendor audio client, video and microphone keep running.
                    _sourceDevice = null;
                    stream.Dispose();
                    stream = null;
                    Pulse.RestoreSpeakers();
                    headsetOnly = _headsetOnlyRequested;
                    OpenCapture(headsetOnly);
                    silenceCount = 0;
                }
                // Never fall more than ~50 ms behind (resume at ~12 ms) after a stall.
                droppedBytes += stream.DropBacklog(SampleBytes * 8, SampleBytes * 2);
                stream.Read(buffer);
                chunks++;
                if (report.Elapsed.TotalSeconds >= 5)
                {
                    Logger.Debug($"audio: {chunks} chunks, {skippedNotReady} not ready, {skippedSilent} silent, {droppedBytes / 192} ms of backlog dropped, {Interlocked.Read(ref _bytesSent) / 1024} KiB sent");
                    report.Restart();
                }
                // Computer audio continues when desktop video switches to the VR bridge.
                // Video-file playback supplies its own audio on this channel.
                var source = SettingsBase<SharedStreamerSettings>.Default.StreamingSource;
                if ((source != StreamingSource.Desktop && source != StreamingSource.VR) ||
                    (!_isMauiDevice && StreamerManager.LastFrameIndex < 0))
                {
                    skippedNotReady++;
                    continue;
                }
                if (IsSilence(buffer))
                {
                    if (++silenceCount > 4)
                    {
                        skippedSilent++;
                        continue;
                    }
                }
                else
                {
                    if (silenceCount > 4)
                    {
                        client.WriteSilenceSample(SampleBytes);
                    }
                    silenceCount = 0;
                }
                buffer.CopyTo(_sample, 0);
                fixed (byte* p = _sample)
                {
                    client.WriteSample((nint)p, SampleBytes);
                }
                Interlocked.Add(ref _bytesSent, SampleBytes);
            }
        }
        catch (Exception ex)
        {
            if (_enabled && !_disposed)
            {
                _lastError = ex.Message;
                Logger.Error(ex, "Audio capture stopped");
            }
        }
        finally
        {
            stream?.Dispose();
            Pulse.RestoreSpeakers();
            _sourceDevice = null;
            _headsetOnlyActive = false;
            Logger.Info($"Audio capture finished ({Interlocked.Read(ref _bytesSent) / 1024} KiB sent)");
        }
    }

    private static bool IsSilence(byte[] data)
    {
        fixed (byte* p = data)
        {
            short* s = (short*)p;
            int n = data.Length / 2;
            for (int i = 0; i < n; i++)
            {
                if (s[i] > 1 || s[i] < -1)
                {
                    return false;
                }
            }
        }
        return true;
    }

    private void OnHeadsetOnlyAudioChanged(object sender, EventArgs e) => _headsetOnlyRequested = SettingsBase<StreamerSettings>.Default.HeadsetOnlyAudio;

    private void OnStreamAudioChanged(object sender, EventArgs e) => SetEnabled(SettingsBase<StreamerSettings>.Default.StreamAudio);

    public void Dispose()
    {
        _disposed = true;
        SettingsBase<StreamerSettings>.Default.StreamAudioChanged -= OnStreamAudioChanged;
        SettingsBase<StreamerSettings>.Default.HeadsetOnlyAudioChanged -= OnHeadsetOnlyAudioChanged;
        SetEnabled(false);
    }
}
