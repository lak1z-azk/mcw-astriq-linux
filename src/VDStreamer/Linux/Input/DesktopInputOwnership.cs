namespace VDStreamer.Linux.Input;

// A physical-mouse takeover lasts until an intentional new remote click.
// Replaying a button held across a VR/local transition would steal focus.
internal sealed class DesktopInputOwnership
{
    private bool _localOwns = true, _released;
    public void Reset() { _localOwns = true; _released = false; }
    public bool AllowRemoteMouse(bool physicalActive, bool vrOrDisabled, bool remotePressed)
    {
        if (physicalActive || vrOrDisabled)
        {
            _localOwns = true;
            _released = !remotePressed;
            return false;
        }
        if (!_localOwns) return true;
        if (!remotePressed) { _released = true; return false; }
        if (!_released) return false;
        _localOwns = false;
        return true;
    }
}
