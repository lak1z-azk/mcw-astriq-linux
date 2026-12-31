# MCW Astriq for Linux

**Stream your Linux desktop and play PC VR games on Meta Quest over Wi-Fi using the Virtual Desktop app you already own.**

I started Astriq because I use Linux and wanted to keep using Virtual Desktop on my Quest. I built on the work of [cudanexus and the vd-streamer-linux contributors](https://github.com/cudanexus/vd-streamer-linux). My focus was getting the full trip from the Linux desktop into SteamVR working on my own hardware, then making those steps easier for other Linux users to repeat.

This is an independent, non-commercial community project. **AI tools helped develop the entire project.** [Development and credits](#development-and-credits) explains how the work was done.

**[Download the latest Linux AppImage](https://github.com/lak1z-azk/mcw-astriq-linux/releases/download/v1.0.2/MCW-Astriq-1.0.2-x86_64.AppImage)** · [Release notes and checksums](https://github.com/lak1z-azk/mcw-astriq-linux/releases/latest) · [Build from source](docs/BUILD.md) · [Contribute](CONTRIBUTING.md) · [MIT License](LICENSE)

## Run the AppImage

Download the AppImage and [SHA-256 file](https://github.com/lak1z-azk/mcw-astriq-linux/releases/download/v1.0.2/MCW-Astriq-1.0.2-x86_64.AppImage.sha256) into the same folder. Open a terminal there and run the following.

```bash
sha256sum -c MCW-Astriq-1.0.2-x86_64.AppImage.sha256 &&
chmod +x MCW-Astriq-1.0.2-x86_64.AppImage &&
./MCW-Astriq-1.0.2-x86_64.AppImage
```

**First launch** asks permission to download Qt for Python from PyPI, the official Streamer package from Virtual Desktop and scrcpy with ADB from Genymobile. Allow around 200 MB of downloads. Astriq verifies each file against a pinned SHA-256 digest and prepares the components under `$XDG_DATA_HOME/mcw-astriq/1.0.2` (normally `~/.local/share/mcw-astriq/1.0.2`). Subsequent launches reuse this folder. You need a licensed copy of [Virtual Desktop](https://www.vrdesktop.net/) on the headset.

Use Linux x86_64 with Python 3.10–3.15, X11 or XWayland, FUSE and the [desktop streaming dependencies](docs/BUILD.md#1-prepare-the-checkout). No compiler or .NET SDK is required for the AppImage. If the setup dialog does not appear, run `./MCW-Astriq-1.0.2-x86_64.AppImage --setup` in a terminal to download the components, then start the app normally.

[Connect your Quest](#connect-your-quest) · [Enable SteamVR](#enable-steamvr) · [Mirror the headset](#mirror-the-headset) · [Version history](#version-history) · [Report a problem](#report-a-problem)

![Astriq 1.0.2 Overview before adding an account, with headset controls, desktop stream details and PC VR status](docs/images/overview.png)

## What runs where

| On your Linux PC | On your Quest |
| --- | --- |
| Astriq captures the desktop, encodes video and routes audio. | Open Virtual Desktop, select your PC and control the desktop. |
| The optional SteamVR bridge handles headset and controller tracking and streams VR frames. | Choose **Launch SteamVR** when you want to enter PC VR. |
| **Mirror Quest** opens a separate viewer for demonstrations. | The headset supplies the view, including the menus you want to show. |

For desktop use, you can leave SteamVR and the bridge off. Connecting the headset never starts SteamVR automatically.

## Connect your Quest

1. Put your Linux PC and Quest on the same local network. Open the AppImage or run `./run.sh` in your source checkout with the virtual environment active.
2. In **Accounts**, enter your Meta username (not your email address). Click **Save accounts**.
3. Open **Virtual Desktop** on the headset, select your PC under **Computers** and choose **Connect**.
4. Check **Overview** on the PC for connection status, latency and the active encoder.

Start with automatic video settings. If you have multiple monitors, check **Settings → Video** to see which display is shared. Audio plays on both the PC and the headset by default. **Settings → Audio → Headset audio only** mutes local playback immediately. The headset microphone has its own switch.

<details>
<summary>View video, encoder and display settings</summary>

![Video settings showing automatic H.264 encoding, headset frame rate preference and primary display capture](docs/images/video.png)

</details>

## Enable SteamVR

> [!IMPORTANT]
> **Only seeing Quit in Virtual Desktop?** Check **Overview → PC VR → Bridge** on the computer. If it says **Disabled**, follow the steps below in **MCW Astriq**. Seeing SteamVR listed under **Runtime** does not mean the bridge is enabled.

Install SteamVR through Steam on the Linux PC first. Close SteamVR if it is already running.

1. In Astriq, open **Settings → Connection → Connection & VR**.
2. Turn on **SteamVR bridge**. The screenshot below shows its initial **off** position.
3. Expand **Advanced connection options** and turn on **Show Launch SteamVR**.
4. Click **Save settings**. Press **Ctrl+Q** to quit Astriq completely, then reopen it. Closing the window can leave Astriq running in the system tray.
5. Reconnect to the PC from Virtual Desktop in the headset. Open the headset menu and select **Launch SteamVR**.

![Connection and VR settings showing the SteamVR bridge switch and collapsed Advanced connection options](docs/images/connection.png)

When you request PC VR, Astriq can register its OpenVR driver and select SteamVR as your OpenXR runtime. If you normally use another OpenXR runtime, check the selection before switching back.

**If the button appears but SteamVR never opens**, check **Overview → PC VR** and **Diagnostics** for an error. Verify that SteamVR and its Steam Linux Runtime files are installed. Astriq 1.0.1 added support for finding these files across separate Steam libraries.

## Mirror the headset

To show someone how you navigate Virtual Desktop, open **Overview → Mirror Quest…**. This optional feature works independently of SteamVR. For a source checkout, [prepare the viewer tools](docs/BUILD.md#4-optional-quest-viewer) first.

- **Already connected through ADB** — Leave the address blank and choose **Start mirror**. Astriq looks for one authorized Quest.
- **Wireless debugging available** — Use **Pair with code…** with the pairing address and code shown on the headset. If automatic detection fails, use the connection IP and port shown by Wireless debugging. The pairing port and connection port can differ.
- **No wireless pairing option** — Use **Set up via USB…** with a data cable and approve debugging in the headset. Follow the prompts before unplugging the cable.
- **Prefer Meta Casting?** Select **Meta Casting…** to open [Meta’s browser viewer](https://horizon.meta.com/casting).

The local viewer uses [scrcpy](https://github.com/Genymobile/scrcpy) and Android Debug Bridge (ADB). It requests video only, with audio and remote control disabled. Try **Show full capture** if the single-eye view cuts off part of a menu.

Use debugging only on a trusted network. Developer Mode alone does not establish an ADB connection. Stopping the viewer leaves wireless debugging available until you disable it or end the USB-enabled session by restarting the headset.

## Testing and compatibility

The main test setup is **Meta Quest 2 · Bazzite Linux x86_64 · NVIDIA GeForce RTX 4070**. Desktop streaming, SteamVR gameplay, audio and microphone routing have been tested on this setup during development.

The 1.0.2 interface and AppImage passed local startup and settings checks. The updated SteamVR launcher was checked against installed Valve libraries and simulated multi-drive layouts. The mirror connection flow was tested with a simulated device. **End-to-end headset confirmation of the latest launch fix and mirroring is still pending.** Other headsets, GPUs and Linux distributions remain unverified.

## Version history

| Version | Changes |
| --- | --- |
| **1.0.2** | First public release with source and a Linux AppImage. Supports both tested media reader APIs in the 1.34.25 installer. Added local Quest mirroring through scrcpy and ADB, wireless pairing where supported, optional USB setup and a full-capture view. Moved Meta Casting into the same dialog. |
| **1.0.1** | Fixed a launch failure caused by looking for Valve’s compatibility libraries in an outdated location. Added Steam library discovery across drives, PC VR setup guidance and a Meta Casting shortcut. |
| **1.0.0** | First MCW Astriq build with a native Linux sidebar, connection overview, account setup, audio and video controls, diagnostics and the SteamVR bridge. |

## Source and contributions

You can fork Astriq, study the code, modify it for your own setup or share improvements through a pull request. You are welcome to keep your changes in your own fork. If a fix could help other Linux users, see [Contributing](CONTRIBUTING.md) for the test commands and review process.

| Where to look | What you will find |
| --- | --- |
| [packaging/public](packaging/public) | Public AppImage launcher, dependency checks and manual packaging script |
| [native-app](native-app) | Python and Qt interface, settings, clipboard, Quest viewer and tests |
| [src/VDStreamer](src/VDStreamer) | C# streaming backend, local API, desktop capture, audio and input |
| [Linux/VR](src/VDStreamer/Linux/VR) | Steam library discovery, OpenXR selection, tracking and video bridge |
| [native-app/vr-driver](native-app/vr-driver) | C++ OpenVR driver, capture helper, GPU shader and native tests |
| [src/VendorTool](src/VendorTool) | Local preparation of the separately supplied protocol libraries |

## License

MCW Astriq source is available under the [MIT License](LICENSE). Keep the copyright and permission notices when sharing copies or substantial portions of the software. The original Linux port retains its copyright notice. [Third-party components](THIRD_PARTY.md) keep their own terms. In particular, do not redistribute a locally built package containing the proprietary Virtual Desktop libraries.

## Development and credits

I used AI coding tools throughout development, including implementation, debugging, testing and documentation. I chose the workflows, tested them on real hardware and used the results to guide fixes. The aim is to share a working Linux setup freely with other people who already use Virtual Desktop.

- **Linux streamer foundation** — [cudanexus/vd-streamer-linux](https://github.com/cudanexus/vd-streamer-linux), copyright © 2026 vd-streamer-linux contributors. The upstream code is available under the [MIT License](https://github.com/cudanexus/vd-streamer-linux/blob/e65c302f13639f044742bdc4951ab1a424c1c929/LICENSE). Credit for the original Linux port belongs to its authors.
- **MCW Astriq** — The work here focuses on the Linux interface, desktop and audio integration, SteamVR bridge, headset mirroring and real-world testing.
- **Third-party software** — Virtual Desktop and its proprietary protocol libraries belong to their respective rights holders. The upstream MIT license does not cover those libraries. They are excluded from this repository. SteamVR, OpenVR, scrcpy, ADB and other dependencies retain their respective licenses.

All original authors retain their rights. All trademarks belong to their respective owners. MCW Astriq is independent of Virtual Desktop, Inc., Meta and Valve. Please direct Astriq-specific questions to this project.

## Report a problem

[Open an issue](https://github.com/lak1z-azk/mcw-astriq-linux/issues/new) with your Astriq version, headset model, Linux distribution, desktop environment, GPU and driver version. Include the steps you took, what you expected and what happened. For SteamVR issues, mention whether **Launch SteamVR** was missing or visible but failed to start.

Share only the relevant error from **Diagnostics**. Remove usernames, addresses, tokens, pairing codes and device identifiers before posting.
