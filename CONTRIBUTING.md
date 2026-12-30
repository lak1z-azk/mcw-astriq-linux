# Contributing to MCW Astriq

Bug reports, compatibility results, documentation fixes and code changes are welcome. You can participate without access to the main repository.

## Propose a change

1. Fork the repository, clone **your fork** and create a branch from its current `main`.
2. Follow the [build guide](docs/BUILD.md) from the dependency setup step. For development, stay on your branch instead of checking out the release tag.
3. Keep the patch focused. Describe the original behavior, your change and how you checked it.
4. Review the staged diff and file list. Exclude vendor libraries, installers, local builds, user settings, access tokens, logs and headset recordings.
5. Push to your fork and open a pull request against `lak1z-azk/mcw-astriq-linux:main`. Anyone can comment or review. The maintainer decides what to merge and publishes releases manually.

Keep the upstream attribution and MIT notice intact. Please submit only changes you have permission to share under the project license.

## Check your work

Use the project root and activate the Python environment described in the build guide. Run the checks relevant to your patch.

| Command | Scope |
| --- | --- |
| `python native-app/qa_mirror.py` | Simulated ADB pairing, device selection and capture options. No headset required. |
| `python native-app/qa_native.py` | Native UI and backend integration with isolated settings, mock Steam and local port 38999. Build the backend first. |
| `python native-app/vr-driver/build.py` | Native compilation and pose, startup, recovery and projection checks. Requires the header checkouts. |
| `VDSTREAMER_VENDOR_DIR="$PWD/build/vendor" dotnet run --project native-app/qa-launch-path` | Checks local SteamVR paths, Qt SSL loading and simulated split libraries. Requires a local SteamVR installation with the Qt 5 layout. Does not launch SteamVR. |
| `python native-app/qa_appimage.py` | Tests a personal AppImage in a visible X11/XWayland session. Requires SteamVR, FUSE, wmctrl, xprop, ImageMagick and port 39099. |

For hardware tests, include your headset, GPU, driver, distribution and desktop environment. Say which checks used a physical headset and which used fixtures. If you could not run a check, mention that in the pull request.

## Report an issue

[Open an issue](https://github.com/lak1z-azk/mcw-astriq-linux/issues/new) with steps to reproduce, the expected result and the actual result. For a connection problem, identify whether it happens during PC discovery, desktop streaming, use of the SteamVR menu or the switch to VR. Share a short, redacted error message. Never post account credentials, pairing codes, IP addresses, tokens or full diagnostic dumps.
