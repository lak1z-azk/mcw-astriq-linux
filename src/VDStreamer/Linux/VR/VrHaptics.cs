using System;
using System.Diagnostics;
using System.IO;
namespace VDStreamer.Linux.VR;

// The stock VD wire payload carries amplitude only. Repeat the envelope in
// each video frame; the public Quest client gives each pulse a 30ms lifetime.
// Frequency cannot be represented by this protocol and is not fabricated.
internal static class VrHaptics
{
    private static readonly object Gate = new();
    private static readonly float[] Amplitude = new float[2];
    private static readonly long[] End = new long[2];
    public static long Events { get; private set; }
    public static bool Receive(byte[] packet)
    {
        if (packet.Length != 24 || BitConverter.ToUInt32(packet, 0) != 0x50484456 || BitConverter.ToUInt32(packet, 4) != 1) return false;
        int hand = BitConverter.ToInt32(packet, 8);
        float duration = BitConverter.ToSingle(packet, 12), frequency = BitConverter.ToSingle(packet, 16), amplitude = BitConverter.ToSingle(packet, 20);
        if (hand < 0 || hand > 1 || !float.IsFinite(duration) || !float.IsFinite(frequency) || !float.IsFinite(amplitude) || duration < 0 || duration > 5 || frequency < 0 || amplitude < 0 || amplitude > 1) return false;
        lock (Gate)
        {
            // Compensate the stock client's fixed 1.5 amplitude multiplier.
            Amplitude[hand] = amplitude / 1.5f;
            End[hand] = Stopwatch.GetTimestamp() + (long)(duration * Stopwatch.Frequency);
            Events++;
        }
        return true;
    }
    public static float Current(int hand)
    {
        lock (Gate) return Stopwatch.GetTimestamp() < End[hand] ? Amplitude[hand] : 0;
    }
    public static void Clear() { lock (Gate) { Array.Clear(Amplitude); Array.Clear(End); } }
}
