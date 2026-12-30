using System;
using System.Threading.Tasks;

namespace VDStreamer.Linux.VR;

// Inverse of the stock Quest client's 65x65 DefoveationPrimitive texture map.
// Centre pixels retain their 1:1 sampling; the outer quarters are compressed.
internal sealed class VrFoveation
{
    private readonly int _rawWidth, _rawHeight, _eyeWidth, _codedWidth, _codedHeight;
    private readonly int[] _x, _y;
    public int CodedEyeWidth => _codedWidth;
    public int CodedEyeHeight => _codedHeight;
    public VrFoveation(int stereoWidth, int height)
    {
        _rawWidth = stereoWidth; _rawHeight = height; _eyeWidth = stereoWidth / 2;
        _codedWidth = (_eyeWidth * 2 / 3) & ~1; _codedHeight = (height * 2 / 3) & ~1;
        if (_codedWidth < 64 || _codedHeight < 64) throw new ArgumentException("VR foveation dimensions too small");
        _x = Map(_codedWidth, _eyeWidth); _y = Map(_codedHeight, _rawHeight);
    }
    public static double Expand(double texture)
        => texture < .125 ? Math.Sqrt(texture / 2) : texture > .875 ? 1 - Math.Sqrt((1 - texture) / 2) : (texture - .125) / 1.5 + .25;
    private static int[] Map(int output, int input)
    {
        var values = new int[output];
        for (int i = 0; i < output; i++) values[i] = Math.Clamp((int)(Expand((i + .5) / output) * input), 0, input - 1);
        return values;
    }
    public unsafe void PackEyes(byte* rgba, int bytes, byte[] left, byte[] right)
    {
        if (bytes != checked(_rawWidth * _rawHeight * 4) || left.Length != _codedWidth * _codedHeight * 4 || right.Length != left.Length) throw new ArgumentException("Invalid VR eye buffers");
        fixed (byte* leftBytes = left, rightBytes = right)
        {
            nint sourceAddress = (nint)rgba, leftAddress = (nint)leftBytes, rightAddress = (nint)rightBytes;
            int centreStart = _codedWidth / 8, centreEnd = _codedWidth * 7 / 8;
            // The stock mapping's central 75% is exactly 1:1 at these sizes.
            bool contiguousCentre = _eyeWidth * 2 == _codedWidth * 3;
            Parallel.For(0, _codedHeight, new ParallelOptions { MaxDegreeOfParallelism = 4 }, row =>
            {
                uint* source = (uint*)sourceAddress + _y[row] * _rawWidth;
                uint* l = (uint*)leftAddress + row * _codedWidth, r = (uint*)rightAddress + row * _codedWidth;
                for (int x = 0; x < (contiguousCentre ? centreStart : _codedWidth); x++) { l[x] = source[_x[x]]; r[x] = source[_x[x] + _eyeWidth]; }
                if (contiguousCentre)
                {
                    long count = (centreEnd - centreStart) * 4L;
                    Buffer.MemoryCopy(source + _x[centreStart], l + centreStart, count, count);
                    Buffer.MemoryCopy(source + _x[centreStart] + _eyeWidth, r + centreStart, count, count);
                    for (int x = centreEnd; x < _codedWidth; x++) { l[x] = source[_x[x]]; r[x] = source[_x[x] + _eyeWidth]; }
                }
            });
        }
    }
    public unsafe byte[] Pack(byte[] rgba)
    {
        if (rgba.Length != checked(_rawWidth * _rawHeight * 4)) throw new ArgumentException("Invalid raw VR pixels");
        var output = new byte[checked(_codedWidth * 2 * _codedHeight * 4)];
        fixed (byte* sourceBytes = rgba, targetBytes = output)
        {
            nint sourceAddress = (nint)sourceBytes, targetAddress = (nint)targetBytes;
            Parallel.For(0, _codedHeight, new ParallelOptions { MaxDegreeOfParallelism = 4 }, row =>
            {
                uint* source = (uint*)sourceAddress + _y[row] * _rawWidth;
                uint* target = (uint*)targetAddress + row * _codedWidth * 2;
                for (int x = 0; x < _codedWidth; x++) { target[x] = source[_x[x]]; target[x + _codedWidth] = source[_x[x] + _eyeWidth]; }
            });
        }
        return output;
    }
}
