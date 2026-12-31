"""Public AppImage launcher. Keeps upstream components in per-user storage."""

import fcntl
import hashlib
import os
from pathlib import Path
import shutil
import subprocess
import sys
import tarfile
import tempfile
import urllib.request
import zipfile

HERE = Path(__file__).resolve().parent
DATA = Path(os.environ.get("XDG_DATA_HOME") or Path.home() / ".local/share") / "mcw-astriq" / "1.0.2"
BACKEND = os.environ["VDSTREAMER_BACKEND"]
UI = DATA / "qt-6.12.0"
VD = DATA / "vendor-1.34.25-8261b9b4"
MIRROR = DATA / "scrcpy-linux-x86_64-v5.2"
os.environ.update(VDSTREAMER_VENDOR_DIR=str(VD), ASTRIQ_MIRROR_DIR=str(MIRROR))

WHEELS = [
    (
        "https://files.pythonhosted.org/packages/49/c2/a04fa003b4360e99d8e3fc2829abacf37396ace63ea1cd616402209ec7c6/shiboken6-6.12.0-cp310-abi3-manylinux_2_34_x86_64.whl",
        "3bde565bb0890044b5c7f63808adddede5abc241e9395a2bfed61919884d6240",
    ),
    (
        "https://files.pythonhosted.org/packages/7b/3c/7597d8dcb36aa8315427635ec6ec9d850ffbad4ce78b9118ac854889f2d3/pyside6_essentials-6.12.0-cp310-abi3-manylinux_2_34_x86_64.whl",
        "16f4b5e41daf49235ae048458243da9efe5f3d8040f9cc5aa454ce69893d3bd9",
    ),
]
STREAMER = (
    "https://download.vrdesktop.net/files/VirtualDesktop.Streamer.Setup.pkg",
    "8261b9b4f7fe5d494122a95a702744d1daabf1d01fd181806b838ebaa4221ead",
)
VIEWER = (
    "https://github.com/Genymobile/scrcpy/releases/download/v5.2/scrcpy-linux-x86_64-v5.2.tar.gz",
    "b5a13b73dd82d39dd2816b68e28c2f1ef8944d116b29b21b7f0ffd4cda174a9d",
)
TITLE = "MCW Astriq 1.0.2"
GRAPHICAL = bool(os.getenv("DISPLAY") or os.getenv("WAYLAND_DISPLAY"))
ZEN = GRAPHICAL and shutil.which("zenity")
KDE = GRAPHICAL and shutil.which("kdialog")
CLI = sys.argv[1:] == ["--setup"]


def dialog(text, error=False):
    print(text, file=sys.stderr, flush=True)
    if CLI:
        return True
    if ZEN:
        return (
            subprocess.call(
                [
                    ZEN,
                    "--error" if error else "--question",
                    "--no-markup",
                    "--title",
                    TITLE,
                    "--width=460",
                    "--text",
                    text,
                ]
            )
            == 0
        )
    if KDE:
        return subprocess.call([KDE, "--title", TITLE, "--error" if error else "--yesno", text]) == 0
    if not error and sys.stdin.isatty():
        return input("Download now? [y/N] ").strip().lower() == "y"
    if not error:
        import tkinter.messagebox as messagebox

        return messagebox.askyesno(TITLE, text)
    return False


def fetch(tmp, url, expected):
    target = tmp / url.rsplit("/", 1)[1]
    print("Downloading", target.name, flush=True)
    digest = hashlib.sha256()
    with urllib.request.urlopen(url, timeout=90) as response, target.open("xb") as out:
        if not response.geturl().startswith("https://"):
            raise RuntimeError("The download did not use HTTPS.")
        while chunk := response.read(1024 * 1024):
            digest.update(chunk)
            out.write(chunk)
            if out.tell() > 200 * 1024 * 1024:
                raise RuntimeError("Unexpected download size.")
    if digest.hexdigest() != expected:
        raise RuntimeError(f"{target.name} has changed. Check GitHub Releases for a supported build.")
    return target


def prepare(tmp):
    if not UI.exists():
        for wheel in WHEELS:
            with zipfile.ZipFile(fetch(tmp, *wheel)) as z:
                z.extractall(tmp / "qt")
        (tmp / "qt").rename(UI)
    if not VD.exists():
        pkg = fetch(tmp, *STREAMER)
        subprocess.run([BACKEND, "setup", "--pkg", str(pkg), "--target", str(tmp / "vendor")], check=True)
        (tmp / "vendor").rename(VD)
    if not MIRROR.exists():
        with tarfile.open(fetch(tmp, *VIEWER)) as archive:
            for member in archive:
                if not member.isfile() or Path(member.name).parent != Path(MIRROR.name):
                    continue
                target = tmp / MIRROR.name / Path(member.name).name
                target.parent.mkdir(exist_ok=True)
                with archive.extractfile(member) as f, target.open("xb") as out:
                    shutil.copyfileobj(f, out)
                if target.name in ("adb", "scrcpy"):
                    target.chmod(0o755)
        for name in ("adb", "scrcpy", "scrcpy-server"):
            if not (tmp / MIRROR.name / name).is_file():
                raise RuntimeError("Incomplete scrcpy download.")
        (tmp / MIRROR.name).rename(MIRROR)


def setup():
    if not (3, 10) <= sys.version_info[:2] <= (3, 15):
        raise RuntimeError("This build requires Python 3.10–3.15.")
    DATA.mkdir(mode=0o700, parents=True, exist_ok=True)
    with (DATA / "setup.lock").open("a") as lock:
        fcntl.flock(lock, fcntl.LOCK_EX)
        if all(d.exists() for d in (UI, VD, MIRROR)):
            return
        if not dialog(
            "Download the required components for this account?\n\n"
            "Astriq will fetch Qt for Python from PyPI, the official Virtual Desktop Streamer "
            "package from vrdesktop.net and scrcpy with ADB from Genymobile on GitHub. "
            "Each download is checked before use. You need your own Virtual Desktop headset app.\n\n"
            "Allow about 200 MB of downloads. Nothing is installed system-wide."
        ):
            raise SystemExit(1)
        progress = None
        if not CLI and ZEN:
            progress = subprocess.Popen(
                [
                    ZEN,
                    "--progress",
                    "--pulsate",
                    "--no-cancel",
                    "--auto-close",
                    "--title",
                    TITLE,
                    "--text=Preparing Astriq for first use…",
                ],
                stdin=subprocess.PIPE,
            )
        elif not CLI and KDE:
            progress = subprocess.Popen(
                [KDE, "--title", TITLE, "--passivepopup", "Preparing Astriq for first use…", "20"]
            )
        try:
            with tempfile.TemporaryDirectory(dir=DATA) as work:
                prepare(Path(work))
        finally:
            if progress is not None and progress.poll() is None:
                progress.terminate()
                progress.wait()


try:
    setup()
    sys.path[:0] = [str(HERE), str(UI)]
    if sys.argv[1:] and sys.argv[1] in ("diagnose", "encoders", "smoke"):
        os.execv(BACKEND, [BACKEND, *sys.argv[1:]])
    from main import main

    if CLI:
        print("MCW Astriq setup complete.")
        raise SystemExit(0)
    sys.argv[0] = "mcw-astriq"
    raise SystemExit(main())
except Exception as exc:
    dialog(f"Astriq could not start. {exc}\n\nRetry or run the AppImage with --setup in a terminal.", True)
    raise SystemExit(1)
