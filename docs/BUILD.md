# Build MCW Astriq 1.0.2 on Linux

For a ready-to-run build, see [Releases](https://github.com/lak1z-azk/mcw-astriq-linux/releases/latest). These instructions cover manual source builds for Linux x86_64. The desktop streamer can run without the C++ driver. Build the driver for PC VR. Local AppImage packaging is optional.

## 1. Prepare the checkout

Use Bash, Git, the .NET 8 SDK and Python with venv and pip. This release was built with SDK 8.0.427 and Python 3.14. For a GitHub source archive, extract it and start inside its top-level directory, skipping the clone commands.

```bash
git clone --branch v1.0.2 https://github.com/lak1z-azk/mcw-astriq-linux.git
cd mcw-astriq-linux
python3.14 -m venv .venv
source .venv/bin/activate
python -m pip install -r native-app/requirements.lock
dotnet --version
```

If you use a private .NET installation, set `DOTNET` to the full path of its executable. Ensure it selects an 8.x SDK. The first restore needs access to NuGet unless you already have the packages cached.

You need a desktop session with X11 or XWayland and the Qt xcb dependencies, including libxcb-cursor. Install GStreamer with the base, good, bad and ugly plugins and a working H.264 encoder. For Wayland capture, install the GStreamer PipeWire plugin and the desktop portal backend for your desktop. Audio uses libpulse and `pactl`, including through PipeWire's PulseAudio compatibility service. The optional Videos tab requires compatible FFmpeg 7 libraries.

## 2. Build the desktop streamer

Download the **macOS Streamer installer** from [Virtual Desktop](https://www.vrdesktop.net/) yourself. The Linux backend uses the managed protocol libraries from that package. You do not need a Mac. Keep the installer outside the checkout and pass its location to the build.

```bash
./build.sh "$HOME/Downloads/VirtualDesktop.Streamer.Setup.pkg"
./run.sh
```

The build produces local compilation references and libraries in `build/vendor*` and the Linux backend in `build/publish-native`. Rebuilding replaces the generated vendor directory. The script selects the media reader API exposed by your package. Both tested 1.34.25 packages compile. Later versions may change the API.

Astriq uses the existing vdstreamer configuration in `~/.config/vdstreamer` and data in `~/.local/share/vdstreamer` unless XDG paths override them. Quit other instances with **Ctrl+Q** before testing a different build.

**Desktop input:** Check that your account has access to `/dev/uinput` if you want to control the PC from the headset. An [example udev rule](../packaging/60-vdstreamer-uinput.rules) is included for review. It grants the active local user access to create input devices. The build does not install it or change your system permissions.

## 3. Add PC VR

Install Steam and SteamVR. Build dependencies include a C++20 compiler (tested with GCC 12), binutils, the Vulkan loader (`libvulkan.so.1`) and a shared shaderc library. Fetch the header revisions used by this release from the project root.

```bash
mkdir -p build/deps
git clone https://github.com/ValveSoftware/openvr.git build/deps/openvr
git -C build/deps/openvr checkout --detach 0924064316de3effbcd1acf1e309182a2deb1c05
git clone https://github.com/KhronosGroup/Vulkan-Headers.git build/deps/Vulkan-Headers
git -C build/deps/Vulkan-Headers checkout --detach 9fbc2a782ee3f8a4db64e7d991e23da75e893f44
python native-app/vr-driver/build.py
./run.sh
```

The build compiles the shader, driver and capture helper. It checks pose handling, recovery, startup and projection without starting SteamVR. The extra `--gpu-test` option requires working graphics hardware. See [Enable SteamVR](../README.md#enable-steamvr) before your first headset session.

## 4. Optional Quest viewer

Download the [scrcpy 5.2 Linux x86_64 archive](https://github.com/Genymobile/scrcpy/releases/download/v5.2/scrcpy-linux-x86_64-v5.2.tar.gz) from Genymobile. To use the viewer when running from source, verify and unpack it locally.

```bash
mkdir -p build/quest-mirror
cp "$HOME/Downloads/scrcpy-linux-x86_64-v5.2.tar.gz" build/quest-mirror/release.tar.gz
echo 'b5a13b73dd82d39dd2816b68e28c2f1ef8944d116b29b21b7f0ffd4cda174a9d  build/quest-mirror/release.tar.gz' | sha256sum -c - &&
    tar -xzf build/quest-mirror/release.tar.gz -C build/quest-mirror
```

You can also point `ASTRIQ_MIRROR_DIR` at a compatible directory containing `scrcpy`, `scrcpy-server` and `adb`. See [Mirror the headset](../README.md#mirror-the-headset).

## 5. Optional local AppImage

**Personal use only.** This package contains the proprietary libraries extracted from your installer. Keep it out of forks, pull requests and public releases.

Complete the previous steps, including the scrcpy archive. Install ImageMagick 7 and desktop-file-utils. Put [appimagetool-x86_64.AppImage](https://github.com/AppImage/appimagetool/releases/tag/continuous) and [runtime-x86_64](https://github.com/AppImage/type2-runtime/releases/tag/continuous) in `build/appimage-tools/`. Verify those downloads with their publishers. Then run the following in the project virtual environment.

```bash
chmod +x build/appimage-tools/appimagetool-x86_64.AppImage
python native-app/package_local.py
cd dist
sha256sum -c MCW-Astriq-1.0.2-x86_64.AppImage.sha256
./MCW-Astriq-1.0.2-x86_64.AppImage
```

The packaging script writes a local file only. It never creates a Git tag or publishes a release.

## 6. Public AppImage packaging

The public release asset uses the [packaging/public](../packaging/public) wrapper from the main branch and the v1.0.2 app code. It omits the installer, extracted vendor libraries, Qt wheels and scrcpy archive. The first-run launcher downloads and verifies these separately.

For the public layout, use a checkout containing the wrapper. Complete steps 1–3 and prepare the AppImage tools, ImageMagick and desktop-file-utils as in step 5. Use the same Streamer package revision as the launcher. Run `python packaging/public/package.py` from the project root. The result and checksum appear in `dist/public/`. This command does not publish anything. Keep the personal package from section 5 private.
