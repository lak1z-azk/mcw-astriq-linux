using System;
using System.Diagnostics;
using System.Threading;
using System.Threading.Tasks;
using NLog;
using VDStreamer.Linux;
using VDStreamer.Linux.VR;
using VDStreamer.Linux.Audio;
using VDStreamer.Linux.Input;
using VirtualDesktop.Core;
using VirtualDesktop.Interfaces;
using VirtualDesktop.Mobile;
using VirtualDesktop.Net;

namespace VDStreamer.Streamer;

/// <summary>
/// Owns the streaming session while a headset is connected: the update loop (desktop or video
/// file streaming), headset input, audio and microphone. Port of the macOS StreamerManager.
/// </summary>
internal static class StreamerManager
{
    private static readonly Logger Logger = LogManager.GetLogger("StreamerManager");
    private static readonly object _updateLock = new();

    private static VideoStreamer _videoStreamer;
    private static volatile bool _isRunning;
    private static bool _hasReleasedInput;
    private static Thread _updateThread;
    private static DispatcherSlim _dispatcher;
    private static AudioCapture _audioCapture;
    private static Microphone _microphone;
    private static DesktopStreamer _desktopStreamer;
    private static FrameData _frameData;
    private static readonly DesktopInputOwnership _inputOwnership = new();

    public static DesktopStreamer DesktopStreamer => _desktopStreamer;

    public static VideoStreamer VideoStreamer => _videoStreamer;

    /// <summary>Index of the last frame request received from the headset (negative while it is not ready).</summary>
    public static int LastFrameIndex => _frameData.FrameIndex;
    public static object SystemAudioStatus => _audioCapture?.Status;

    public static bool IsPhysicalMouseActive => PhysicalMouseMonitor.Active;

    public static bool InvokeRequired
    {
        get
        {
            DispatcherSlim dispatcher = _dispatcher;
            return dispatcher != null && !dispatcher.CheckAccess();
        }
    }

    public static void Initialize()
    {
        ConnectionManager.Initialize();
        VrBridge.Start();
        PhysicalMouseMonitor.Start();
        _videoStreamer = new VideoStreamer();
        SettingsBase<DynamicSettings>.Default.IsConnectedChanged += OnIsConnectedChanged;
        SettingsBase<StreamerSettings>.Default.PreferredCodecChanged += (_, _) => InvokeAsync(() =>
        {
            if (_isRunning && SettingsBase<SharedStreamerSettings>.Default.StreamingSource == StreamingSource.Desktop)
            {
                _desktopStreamer?.ReleaseStreams();
            }
        });
        SettingsBase<SharedStreamerSettings>.Default.StreamingSourceChanged += OnStreamingSourceChanged;
    }

    public static void Shutdown()
    {
        SettingsBase<DynamicSettings>.Default.IsConnectedChanged -= OnIsConnectedChanged;
        SettingsBase<SharedStreamerSettings>.Default.StreamingSourceChanged -= OnStreamingSourceChanged;
        _isRunning = false;
        _updateThread?.Join(3000);
        VrBridge.Stop();
        PhysicalMouseMonitor.Stop();
        ConnectionManager.Shutdown();
        Pulse.RestoreSpeakers();
        Pulse.RestoreMicrophone();
        _videoStreamer?.Dispose();
        InputInjector.Shutdown();
        SystemInfo.ResumeSleep();
    }

    public static Task InvokeAsync(Action action)
    {
        DispatcherSlim dispatcher = _dispatcher;
        if (dispatcher == null || dispatcher.CheckAccess())
        {
            action();
            return Task.CompletedTask;
        }
        // The trimmed compatibility library's InvokeAsync(Action) runs the
        // callback but returns an orphan TaskCompletionSource.Task. Own the
        // completion explicitly so the first VR frame can await this handoff.
        var completion = new TaskCompletionSource<object>(TaskCreationOptions.RunContinuationsAsynchronously);
        dispatcher.Post(_ =>
        {
            try { action(); completion.TrySetResult(null); }
            catch (Exception ex) { completion.TrySetException(ex); Logger.Error(ex, "Streaming callback failed"); }
        }, null);
        return completion.Task;
    }

    private static void UpdateLoop()
    {
        lock (_updateLock)
        {
            StreamingSource streamingSource = SettingsBase<SharedStreamerSettings>.Default.StreamingSource;
            try
            {
                InputInjector.ScrollSpeed = SettingsBase<StreamerSettings>.Default.ScrollSpeed;
                InputInjector.Initialize();
                var receiveThread = new Thread(ReceiveFrameData) { Name = "ReceiveFrameData", Priority = ThreadPriority.AboveNormal, IsBackground = true };
                receiveThread.Start();
                _dispatcher = new DispatcherSlim();
                _audioCapture = new AudioCapture();
                _microphone = new Microphone(ConnectionManager.AudioClient);
                _desktopStreamer = new DesktopStreamer();
                while (_isRunning)
                {
                    _dispatcher.RunCallbacks();
                    streamingSource = SettingsBase<SharedStreamerSettings>.Default.StreamingSource;
                    switch (streamingSource)
                    {
                        case StreamingSource.Desktop:
                            if (VrBridge.DesktopVideoSuspended) Thread.Sleep(1);
                            else _desktopStreamer.Update();
                            continue;
                        case StreamingSource.Video:
                            if (!SettingsBase<SharedMobileSettings>.Default.IsVideoPaused)
                            {
                                _videoStreamer.Update();
                                continue;
                            }
                            break;
                    }
                    Thread.Sleep(1);
                }
            }
            catch (Exception exception)
            {
                Logger.Error(exception, "Error streaming " + streamingSource);
                SettingsBase<DynamicSettings>.Default.StatusMessage = "Streaming error: " + exception.Message;
                ConnectionManager.MessagingClient.Disconnect();
            }
            finally
            {
                ReleaseResources();
            }
        }
    }

    private static void ReleaseResources()
    {
        DispatcherSlim dispatcher = Interlocked.Exchange(ref _dispatcher, null);
        try
        {
            dispatcher?.RunCallbacks();
        }
        catch
        {
        }
        Interlocked.Exchange(ref _desktopStreamer, null)?.Dispose();
        Interlocked.Exchange(ref _audioCapture, null)?.Dispose();
        Interlocked.Exchange(ref _microphone, null)?.Dispose();
        InputInjector.Shutdown();
    }

    private static void ReceiveFrameData()
    {
        try
        {
            NetDataClient dataClient = ConnectionManager.DataClient;
            DynamicSettings dynamicSettings = SettingsBase<DynamicSettings>.Default;
            SharedStreamerSettings sharedStreamer = SettingsBase<SharedStreamerSettings>.Default;
            ref RawInputState inputState = ref _frameData.InputState;
            while (_isRunning)
            {
                try
                {
                    dataClient.ReadFrameData(ref _frameData);
                    VrBridge.Observe(ref _frameData);
                    bool suppressed = sharedStreamer.StreamingSource == StreamingSource.VR || VrBridge.DesktopInputSuspended || !SettingsBase<StreamerSettings>.Default.DesktopInputEnabled;
                    bool pressed = (inputState.LeftPointerState.Active && (inputState.LeftPointerState.LeftDown || inputState.LeftPointerState.MiddleDown || inputState.LeftPointerState.RightDown)) || (inputState.RightPointerState.Active && (inputState.RightPointerState.LeftDown || inputState.RightPointerState.MiddleDown || inputState.RightPointerState.RightDown)) || (inputState.MouseState.Active && (inputState.MouseState.LeftButton || inputState.MouseState.MiddleButton || inputState.MouseState.RightButton));
                    bool allowMouse = _inputOwnership.AllowRemoteMouse(IsPhysicalMouseActive, suppressed, pressed);
                    if (suppressed)
                    {
                        if (!_hasReleasedInput) { InputInjector.ReleaseRemoteInput(); _hasReleasedInput = true; }
                        dynamicSettings.Latency = (int)(_frameData.Latency * 1000f);
                        continue;
                    }
                    _hasReleasedInput = false;
                    InputInjector.UpdateKeyboard(ref inputState.KeyboardState, _frameData.LockStates);
                    if (allowMouse)
                    {
                        bool isMouseRelative = !inputState.ControllerState.TrackpadStatus;
                        bool isTrackpad = inputState.ControllerState.LeftTrigger > 0;
                        if (sharedStreamer.StreamingSource == StreamingSource.Desktop)
                            InputInjector.UpdateDesktopPointers(ref inputState, isMouseRelative, isTrackpad);
                        dynamicSettings.CursorVisible = !inputState.IsPointerActive && !inputState.MouseState.Active && isMouseRelative;
                    }
                    if (!allowMouse) InputInjector.ReleasePointerInput();
                    dynamicSettings.Latency = (int)(_frameData.Latency * 1000f);
                }
                catch (Exception ex)
                {
                    if (_isRunning)
                    {
                        Logger.Debug(ex, "ReadFrameData");
                    }
                    dataClient.Disconnect();
                    break;
                }
            }
        }
        finally
        {
            _frameData.FrameIndex = 0;
        }
    }

    private static void OnIsConnectedChanged(object sender, EventArgs e)
    {
        _inputOwnership.Reset();
        if (SettingsBase<DynamicSettings>.Default.IsConnected)
        {
            Logger.Info("Headset connected: " + ConnectionManager.DescribeHeadset());
            SystemInfo.WakeUpDisplay();
            try
            {
                Process.GetCurrentProcess().PriorityClass = ProcessPriorityClass.AboveNormal;
            }
            catch
            {
            }
            _isRunning = true;
            _updateThread = new Thread(UpdateLoop) { Name = "Update Thread", IsBackground = true, Priority = ThreadPriority.AboveNormal };
            _updateThread.Start();
            SystemInfo.PreventSleep();
            SettingsBase<StreamerSettings>.Default.LastConnectDate = DateTime.UtcNow.Date;
        }
        else
        {
            Logger.Info("Headset disconnected");
            _isRunning = false;
            SystemInfo.ResumeSleep();
            try
            {
                Process.GetCurrentProcess().PriorityClass = ProcessPriorityClass.Normal;
            }
            catch
            {
            }
            if (SettingsBase<StreamerSettings>.Default.LockComputer)
            {
                SystemInfo.LockComputer();
            }
        }
    }

    private static void OnStreamingSourceChanged(object sender, StreamingSourceChangedEventArgs e)
    {
        if (InvokeRequired)
        {
            InvokeAsync(() => OnStreamingSourceChanged(e.OldValue));
        }
        else
        {
            OnStreamingSourceChanged(e.OldValue);
        }
    }

    private static void OnStreamingSourceChanged(StreamingSource old)
    {
        VrBridge.SourceChanged();
        if (SettingsBase<DynamicSettings>.Default.IsConnected)
        {
            _desktopStreamer?.ReleaseStreams();
        }
    }
}
