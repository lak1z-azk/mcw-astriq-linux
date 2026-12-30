# Credits and third-party components

MCW Astriq builds on [vd-streamer-linux at e65c302](https://github.com/cudanexus/vd-streamer-linux/tree/e65c302f13639f044742bdc4951ab1a424c1c929). Its MIT notice is preserved in [LICENSE](LICENSE). The C# sources include that port and our modifications. The Linux UI, SteamVR integration and packaging changes are part of Astriq.

## Included in the source tree

- The [FFmpeg nv-codec headers](https://github.com/FFmpeg/nv-codec-headers) under [native-app/vr-driver/vendor/ffnvcodec](native-app/vr-driver/vendor/ffnvcodec) retain the permissive notices at the top of each file. These headers describe interfaces to NVIDIA libraries. They do not include a GPU driver.
- The [Mono.Cecil](docs/licenses/Mono.Cecil.txt) and [Tmds.DBus](docs/licenses/Tmds.DBus.txt) notices accompany the NuGet dependency declarations. The builds use the packages from NuGet.

## Supplied separately

- [Virtual Desktop](https://www.vrdesktop.net/) is proprietary. The headset app, installer, extracted assemblies and compiled packages containing them are excluded from this source release. You must obtain your own copy and comply with the applicable terms. The upstream compatibility code prepares assemblies locally for Linux. The MIT license grants no rights to those assemblies. Do not redistribute a private build containing them.
- [OpenVR](https://github.com/ValveSoftware/openvr) and [Vulkan-Headers](https://github.com/KhronosGroup/Vulkan-Headers) are external build inputs. The driver build copies their license notices into its local output. SteamVR and GPU drivers are installed separately.
- [PySide6 and Shiboken](https://doc.qt.io/qtforpython-6/), [Python](https://www.python.org/), [.NET](https://github.com/dotnet/runtime), GStreamer, PipeWire, PulseAudio and the other system dependencies keep their respective licenses.
- The optional mirror uses [scrcpy](https://github.com/Genymobile/scrcpy) and [Android Debug Bridge](https://developer.android.com/tools/adb). Optional local packaging uses [PyInstaller](https://pyinstaller.org/) and [AppImage](https://appimage.org/) tools.

All trademarks remain with their respective owners. This community project is independent of the companies and projects named above.
