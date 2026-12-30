namespace VDStreamer.Linux.Input;
internal static class PointerMotionPolicy
{
    public static int Select(int previous, bool mouseActive, bool mouseIntent, bool laserActive, bool laserPressed)
        => mouseActive && mouseIntent ? 2 : laserActive && laserPressed ? 1 : previous == 1 && laserActive ? 1 : previous == 2 && mouseActive ? 2 : laserActive ? 1 : mouseActive ? 2 : 0;
    public static bool Move(bool active, float x, float y)
        => active && float.IsFinite(x) && float.IsFinite(y);
}
