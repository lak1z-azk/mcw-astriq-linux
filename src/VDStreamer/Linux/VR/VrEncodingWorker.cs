using System;
using System.Collections.Generic;
using System.Collections.Concurrent;
using System.Diagnostics;
using System.IO;
using System.IO.MemoryMappedFiles;
using Microsoft.Win32.SafeHandles;
using System.Runtime.InteropServices;
using System.Threading;
using VDStreamer.Streamer;
using VDStreamer.Vendor;
using VirtualDesktop.Core;
using VirtualDesktop.Mobile;

namespace VDStreamer.Linux.VR;

// Only private redirected control/encoded pipes and anonymous shared RAM: this worker never starts discovery, network
// services, input devices or SteamVR. Native media crashes stay in the child.
internal sealed unsafe class VrEncodingWorker : IDisposable
{
    private const int SlotCount = 3, SlotBytes = 64 * 1024 * 1024;
    private readonly Process _child;
    private readonly FileStream _sharedFile;
    private readonly MemoryMappedFile _mapping;
    private readonly MemoryMappedViewAccessor _view;
    private readonly BlockingCollection<int> _freeSlots = new(SlotCount);
    private readonly int[] _leased = new int[SlotCount];
    private readonly CancellationTokenSource _cancel = new();
    private byte* _shared;
    [DllImport("libc", SetLastError = true)] private static extern int memfd_create(string name, uint flags);
    [DllImport("libc", SetLastError = true)] private static extern int ftruncate(int fd, long size);
    [DllImport("libc", SetLastError = true)] private static extern int fchmod(int fd, uint mode);
    [DllImport("libc", SetLastError = true)] private static extern int fcntl(int fd, int command, int flags);
    private readonly Thread _reader;
    private readonly int _fps;
    private readonly Action<VrFrame, byte[], byte[]> _deliver;
    private volatile bool _stopping;
    public string FailureReason;
    public int ProcessId => _child.Id;
    public int ExitCodeOnStop { get; private set; }
    public VrEncodingWorker(int fps, bool annexB, Action<VrFrame, byte[], byte[]> deliver = null)
    {
        _fps = fps; _deliver = deliver;
        string executable = Environment.GetEnvironmentVariable("VDSTREAMER_VR_ENCODER_BACKEND") ?? Environment.ProcessPath;
        int fd = memfd_create("vdvr-frames", 3); // CLOEXEC | ALLOW_SEALING, anonymous RAM only
        if (fd < 0) throw new IOException("VR shared RAM allocation failed: " + Marshal.GetLastPInvokeError());
        _sharedFile = new FileStream(new SafeFileHandle((nint)fd, ownsHandle: true), FileAccess.ReadWrite);
        try
        {
            if (fchmod(fd, 0x180) != 0 || ftruncate(fd, (long)SlotBytes * SlotCount) != 0 || fcntl(fd, 1033, 7) != 0)
                throw new IOException("VR shared RAM setup failed: " + Marshal.GetLastPInvokeError());
            // Seal shrink/grow/seal. Contents stay writable only through the
            // parent's mapping; the encoder maps the same fd read-only.
            _mapping = MemoryMappedFile.CreateFromFile(_sharedFile, null, (long)SlotBytes * SlotCount, MemoryMappedFileAccess.ReadWrite, HandleInheritability.None, leaveOpen: true);
            _view = _mapping.CreateViewAccessor(0, 0, MemoryMappedFileAccess.ReadWrite);
            _view.SafeMemoryMappedViewHandle.AcquirePointer(ref _shared);
            for (int i = 0; i < SlotCount; i++) _freeSlots.Add(i);
        }
        catch { ReleaseSharedMemory(); throw; }
        var start = new ProcessStartInfo(executable) { UseShellExecute = false, RedirectStandardInput = true, RedirectStandardOutput = true, RedirectStandardError = true };
        start.ArgumentList.Add("vr-encoder-worker"); start.ArgumentList.Add(fps.ToString()); start.ArgumentList.Add(annexB ? "1" : "0");
        start.ArgumentList.Add($"/proc/{Environment.ProcessId}/fd/{fd}");
        start.Environment.Remove("LD_PRELOAD"); start.Environment.Remove("LD_LIBRARY_PATH");
        _child = new Process { StartInfo = start };
        _child.ErrorDataReceived += (_, e) => { if (!string.IsNullOrWhiteSpace(e.Data)) NLog.LogManager.GetLogger("VrEncoderWorker").Info(e.Data); };
        try
        {
            if (!_child.Start()) throw new IOException("VR encoder worker could not start");
            _child.BeginErrorReadLine();
            _reader = new Thread(ReadOutput) { Name = "Stereo VR output", IsBackground = true }; _reader.Start();
        }
        catch
        {
            try { if (!_child.HasExited) { _child.Kill(); _child.WaitForExit(1000); } } catch (InvalidOperationException) { }
            _child.Dispose(); ReleaseSharedMemory(); throw;
        }
    }
    private int TakeSlot(VrFrame frame)
    {
        if (_stopping || FailureReason != null || _child.HasExited) throw new IOException(FailureReason ?? "VR encoder worker exited");
        if (frame.Bytes < 1 || frame.Bytes > SlotBytes) throw new InvalidDataException("VR frame exceeds shared slot");
        if (!_freeSlots.TryTake(out int slot, 3000, _cancel.Token)) throw new IOException("VR encoder stopped consuming shared frames");
        if (Interlocked.Exchange(ref _leased[slot], 1) != 0) throw new IOException("VR raw slot is still in use");
        return slot;
    }
    private void Submit(VrFrame frame, int slot)
    {
        var input = _child.StandardInput.BaseStream;
        input.Write(frame.HeaderBytes); Span<byte> index = stackalloc byte[4];
        System.Buffers.Binary.BinaryPrimitives.WriteInt32LittleEndian(index, slot); input.Write(index);
    }
    public void Push(VrFrame frame, byte[] pixels)
    {
        if (pixels.Length != frame.Bytes) throw new InvalidDataException("VR raw byte size differs");
        int slot = TakeSlot(frame);
        pixels.AsSpan().CopyTo(new Span<byte>(_shared + (long)slot * SlotBytes, frame.Bytes));
        Submit(frame, slot);
    }
    public void ReadAndPush(VrFrame frame, Stream source)
    {
        int slot = TakeSlot(frame);
        // Read the Unix socket straight into the slot. No managed 26MB frame
        // and no extra raw-frame copy into the encoder's anonymous stdin pipe.
        source.ReadExactly(new Span<byte>(_shared + (long)slot * SlotBytes, frame.Bytes));
        Submit(frame, slot);
    }
    private void ReadOutput()
    {
        bool first = true;
        try
        {
            using var input = new BinaryReader(_child.StandardOutput.BaseStream);
            while (!_stopping)
            {
                int kind = input.ReadByte();
                if (kind == 1)
                {
                    int slot = input.ReadInt32();
                    if (slot < 0 || slot >= SlotCount || Interlocked.Exchange(ref _leased[slot], 0) != 1 || !_freeSlots.TryAdd(slot)) throw new InvalidDataException("Invalid VR slot acknowledgement");
                    continue;
                }
                if (kind != 2) throw new InvalidDataException("Invalid VR worker output message");
                byte[] header = input.ReadBytes(88); if (header.Length != 88) throw new EndOfStreamException("VR encoder worker output ended");
                var frame = VrFrame.Parse(header); int leftSize = input.ReadInt32(), rightSize = input.ReadInt32();
                if (leftSize < 1 || rightSize < 1 || leftSize > 8 * 1024 * 1024 || rightSize > 8 * 1024 * 1024) throw new InvalidDataException("Invalid encoded eye size");
                byte[] left = input.ReadBytes(leftSize), right = input.ReadBytes(rightSize);
                if (left.Length != leftSize || right.Length != rightSize) throw new EndOfStreamException("Incomplete stereo VR pair");
                if (_deliver != null) _deliver(frame, left, right);
                else if (VrBridge.EncodedStereo(frame, _fps, left, right, first)) first = false;
            }
        }
        catch (Exception ex) { if (!_stopping) { FailureReason = ex.Message; VrBridge.ReportEncodingFailure(ex.Message); Abort(); } }
    }
    public void Abort()
    {
        _stopping = true; _cancel.Cancel();
        try { if (!_child.HasExited) { _child.Kill(); _child.WaitForExit(1000); } } catch (InvalidOperationException) { }
    }
    public void Dispose()
    {
        _stopping = true; _cancel.Cancel();
        try { _child.StandardInput.Close(); } catch (IOException) { }
        if (!_child.WaitForExit(1500)) Abort();
        if (!_child.HasExited) _child.WaitForExit(1000);
        ExitCodeOnStop = _child.HasExited ? _child.ExitCode : -1;
        _reader.Join(3000);
        _child.Dispose();
        ReleaseSharedMemory();
    }
    private void ReleaseSharedMemory()
    {
        if (_shared != null) { _view.SafeMemoryMappedViewHandle.ReleasePointer(); _shared = null; }
        _view?.Dispose(); _mapping?.Dispose(); _sharedFile?.Dispose(); _freeSlots.Dispose(); _cancel.Dispose();
    }

    [StructLayout(LayoutKind.Sequential)] private struct Limit { public ulong Current, Maximum; }
    [DllImport("libc", EntryPoint = "_exit")] private static extern void ExitWorker(int status);
    [DllImport("libc")] private static extern int setrlimit(int resource, ref Limit limit);
    public static int Run(string[] args)
    {
        // A broken native teardown must not generate a large child core or
        // take down the desktop backend. Active-worker failures are reported.
        var limit = new Limit(); setrlimit(4, ref limit);
        Stream output = Console.OpenStandardOutput(); Console.SetOut(Console.Error);
        VendorRuntime.Initialize("VrEncoderWorkerLog.txt");
        int fps = Math.Clamp(int.Parse(args[0]), 30, 144);
        SettingsBase<SharedMobileSettings>.Default.UseAnnexB = args[1] == "1";
        if (!Gst.EnsureInitialized()) throw new IOException(Gst.InitError);
        using Stream input = Console.OpenStandardInput();
        using var sharedFile = new FileStream(args[2], FileMode.Open, FileAccess.Read, FileShare.ReadWrite);
        if (sharedFile.Length != (long)SlotBytes * SlotCount) throw new InvalidDataException("Invalid VR shared RAM size");
        using var mapping = MemoryMappedFile.CreateFromFile(sharedFile, null, 0, MemoryMappedFileAccess.Read, HandleInheritability.None, leaveOpen: true);
        using var view = mapping.CreateViewAccessor(0, 0, MemoryMappedFileAccess.Read);
        byte* shared = null; view.SafeMemoryMappedViewHandle.AcquirePointer(ref shared);
        using var reader = new BinaryReader(input);
        using var writer = new BinaryWriter(output);
        var outputGate = new object();
        using var pairs = new BlockingCollection<(VrFrame Frame, byte[] Left, byte[] Right)>(3);
        var gate = new object(); var pending = new Dictionary<VrFrame, byte[][]>();
        Exception sendError = null;
        var sender = new Thread(() =>
        {
            try { foreach (var pair in pairs.GetConsumingEnumerable()) { lock (outputGate) { writer.Write((byte)2); writer.Write(pair.Frame.HeaderBytes); writer.Write(pair.Left.Length); writer.Write(pair.Right.Length); writer.Write(pair.Left); writer.Write(pair.Right); writer.Flush(); } } }
            catch (Exception ex) { sendError = ex; }
        })
        { Name = "Stereo pair pipe", IsBackground = true }; sender.Start();
        bool Collect(int eye, VrFrame frame, byte[] bytes, int size)
        {
            byte[] left = null, right = null;
            lock (gate)
            {
                if (!pending.TryGetValue(frame, out var pair)) { pair = new byte[2][]; pending.Add(frame, pair); }
                if (pair[eye] != null) throw new IOException("Duplicate encoded eye");
                pair[eye] = bytes.AsSpan(0, size).ToArray();
                if (pair[0] != null && pair[1] != null) { left = pair[0]; right = pair[1]; pending.Remove(frame); }
                if (pending.Count > 8) throw new IOException("Stereo encoders lost frame pairing");
            }
            if (left != null) pairs.Add((frame, left, right));
            return true;
        }
        VrEncoder leftEncoder = null, rightEncoder = null; VrFoveation foveation = null;
        long frames = 0; double readMs = 0, packMs = 0, pushMs = 0;
        byte[] leftPixels = null, rightPixels = null;
        try
        {
            byte[] header = new byte[88];
            for (; ; )
            {
                long begin = Stopwatch.GetTimestamp();
                int first = input.ReadByte(); if (first < 0) break; header[0] = (byte)first; input.ReadExactly(header.AsSpan(1));
                var raw = VrFrame.Parse(header); int slot = reader.ReadInt32();
                if (slot < 0 || slot >= SlotCount) throw new InvalidDataException("Invalid VR raw slot");
                readMs += Stopwatch.GetElapsedTime(begin).TotalMilliseconds;
                if (sendError != null) throw new IOException("Stereo output pipe stopped", sendError);
                if (foveation == null)
                {
                    foveation = new VrFoveation(raw.Width, raw.Height);
                    leftPixels = new byte[foveation.CodedEyeWidth * foveation.CodedEyeHeight * 4]; rightPixels = new byte[leftPixels.Length];
                    leftEncoder = new VrEncoder(foveation.CodedEyeWidth, foveation.CodedEyeHeight, fps, -1, (f, rate, data, size, initial) => Collect(0, f, data, size), packedEye: true);
                    rightEncoder = new VrEncoder(foveation.CodedEyeWidth, foveation.CodedEyeHeight, fps, -1, (f, rate, data, size, initial) => Collect(1, f, data, size), packedEye: true);
                }
                var coded = new VrFrame { Width = foveation.CodedEyeWidth, Height = foveation.CodedEyeHeight, FrameIndex = raw.FrameIndex, Bytes = foveation.CodedEyeWidth * foveation.CodedEyeHeight * 4, HeaderBytes = raw.HeaderBytes, RenderPose = raw.RenderPose };
                begin = Stopwatch.GetTimestamp();
                foveation.PackEyes(shared + (long)slot * SlotBytes, raw.Bytes, leftPixels, rightPixels);
                // No reader may touch this raw slot after the ACK. Reuse only
                // after the complete foveation copy into private eye buffers.
                lock (outputGate) { writer.Write((byte)1); writer.Write(slot); writer.Flush(); }
                packMs += Stopwatch.GetElapsedTime(begin).TotalMilliseconds; begin = Stopwatch.GetTimestamp();
                leftEncoder.Push(coded, leftPixels); rightEncoder.Push(coded, rightPixels);
                pushMs += Stopwatch.GetElapsedTime(begin).TotalMilliseconds;
                if (++frames % 60 == 0) { Console.Error.WriteLine($"VR timings: read {readMs / 60:F2} ms, foveation {packMs / 60:F2} ms, submit {pushMs / 60:F2} ms"); readMs = packMs = pushMs = 0; }
            }
        }
        catch (Exception ex)
        {
            Console.Error.WriteLine("VR encoding worker failed: " + ex.Message);
            ExitWorker(1);
        }
        // EOF is the parent's stop request. These CUDA contexts belong only
        // to this process: let the OS retire them together. Calling native
        // NVENC teardown one session at a time reproduces the driver crash.
        ExitWorker(0);
        return 0;
    }
}
