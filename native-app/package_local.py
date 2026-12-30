"""Optional packaging for personal use only. Never upload the resulting AppImage."""

from pathlib import Path
import hashlib
import json
import os
import shutil
import subprocess
import sys
import sysconfig
import tarfile

from product import APP_NAME, VERSION, ARTIFACT_NAME

root = Path(__file__).resolve().parents[1]
native = root / "native-app"
tools = root / "build/appimage-tools"
env = os.environ.copy()
for path in [
    tools / "appimagetool-x86_64.AppImage",
    tools / "runtime-x86_64",
    root / "build/vendor/VirtualDesktop.Net.dll",
    root / "build/publish-native/vdstreamer",
    root / "build/openvr-driver/bin/linux64/driver_vdlinux.so",
    root / "build/vdvr-capture-helper",
]:
    if not path.is_file():
        raise SystemExit(f"Missing {path}. See docs/BUILD.md.")
(root / "dist").mkdir(exist_ok=True)
subprocess.run(
    [
        sys.executable,
        "-m",
        "PyInstaller",
        "--noconfirm",
        "--clean",
        "--onedir",
        "--windowed",
        "--name",
        "mcw-astriq",
        "--distpath",
        str(root / "build/native-gui"),
        "--workpath",
        str(root / "build/native-pyinstaller"),
        "--specpath",
        str(root / "build"),
        "--exclude-module",
        "PySide6.QtWebEngineCore",
        "--exclude-module",
        "PySide6.QtWebEngineWidgets",
        "--exclude-module",
        "PySide6.QtQml",
        "--exclude-module",
        "PySide6.QtQuick",
        "--add-data",
        str(native / "assets") + ":assets",
        str(native / "main.py"),
    ],
    env=env,
    check=True,
)
stage = root / "build/MCW-Astriq.AppDir"
if stage.exists():
    shutil.rmtree(stage)
lib = stage / "usr/lib"
lib.mkdir(parents=True)
mirror = root / "build/quest-mirror"
archive = mirror / "release.tar.gz"
if (
    not archive.exists()
    or hashlib.sha256(archive.read_bytes()).hexdigest()
    != "b5a13b73dd82d39dd2816b68e28c2f1ef8944d116b29b21b7f0ffd4cda174a9d"
):
    raise RuntimeError(
        "Place the official scrcpy-linux-x86_64-v5.2.tar.gz in build/quest-mirror/release.tar.gz"
    )
with tarfile.open(archive) as tar:
    tar.extractall(lib, filter="data")
(lib / "scrcpy-linux-x86_64-v5.2").rename(lib / "quest-mirror")
shutil.copytree(root / "build/publish-native", lib / "vdstreamer")
shutil.copy2(root / "build/vdvr-capture-helper", lib / "vdstreamer/vdvr-capture-helper")
shutil.copytree(root / "build/vendor", lib / "vdstreamer/vendor")
shutil.copytree(root / "build/openvr-driver", lib / "vdstreamer/openvr-driver")
shutil.copytree(root / "build/native-gui/mcw-astriq", lib / "mcw-astriq")
shutil.copy2(native / "assets/astriq.svg", stage / "mcw-astriq.svg")
subprocess.run(
    [
        "magick",
        "-background",
        "none",
        str(stage / "mcw-astriq.svg"),
        "-resize",
        "256x256",
        str(stage / "mcw-astriq.png"),
    ],
    check=True,
)
(stage / ".DirIcon").symlink_to("mcw-astriq.png")
(stage / "mcw-astriq.desktop").write_text("""[Desktop Entry]
Type=Application
Name=MCW Astriq
Comment=Wireless desktop and PC VR for Virtual Desktop on Meta Quest
Exec=AppRun
Icon=mcw-astriq
Terminal=false
Categories=Network;RemoteAccess;
StartupNotify=true
StartupWMClass=mcw-astriq
""")
(stage / "AppRun").write_text(
    """#!/usr/bin/env bash
set -euo pipefail
APPDIR_LOCAL="$(cd -- "$(dirname -- "${BASH_SOURCE[0]}")" && pwd)"
export ASTRIQ_MIRROR_DIR="$APPDIR_LOCAL/usr/lib/quest-mirror"
export VDSTREAMER_BACKEND="$APPDIR_LOCAL/usr/lib/vdstreamer/vdstreamer"
export VDSTREAMER_VENDOR_DIR="$APPDIR_LOCAL/usr/lib/vdstreamer/vendor"
export VDSTREAMER_VR_CAPTURE_HELPER="$APPDIR_LOCAL/usr/lib/vdstreamer/vdvr-capture-helper"
export VDSTREAMER_VR_DRIVER_DIR="$APPDIR_LOCAL/usr/lib/vdstreamer/openvr-driver"
export VDSTREAMER_ICON="$APPDIR_LOCAL/mcw-astriq.svg"
export VDSTREAMER_APPIMAGE=1
export VDSTREAMER_NATIVE_GUI=1
export QT_QPA_PLATFORM=xcb
unset PYTHONHOME PYTHONPATH QT_PLUGIN_PATH QT_QPA_PLATFORM_PLUGIN_PATH
case "${1:-}" in
  --version|version) printf '%s\\n' "PRODUCT_NAME PRODUCT_VERSION"; exit 0 ;;
  diagnose|encoders|smoke) exec "$VDSTREAMER_BACKEND" "$@" ;;
esac
exec "$APPDIR_LOCAL/usr/lib/mcw-astriq/mcw-astriq" "$@"
""".replace("PRODUCT_NAME", APP_NAME).replace("PRODUCT_VERSION", VERSION)
)
(stage / "AppRun").chmod(0o755)
doc = stage / "usr/share/doc/mcw-astriq"
doc.mkdir(parents=True)
for name in ["README.md", "LICENSE", "THIRD_PARTY.md"]:
    shutil.copy2(root / name, doc / name)
shutil.copytree(root / "docs/licenses", doc / "docs/licenses")
shutil.copy2(native / "requirements.lock", doc / "requirements.lock")
site = Path(sysconfig.get_path("purelib"))
for package in site.glob("*.dist-info"):
    licenses = package / "licenses"
    if licenses.is_dir():
        shutil.copytree(licenses, doc / "licenses" / package.name)
for p in stage.rglob("*"):
    if not p.is_symlink():
        p.chmod(0o755 if p.is_dir() or p.stat().st_mode & 0o100 else 0o644)
assert not list(stage.rglob("*QtWebEngine*"))
assert not list(stage.rglob("api-token"))
subprocess.run(["desktop-file-validate", str(stage / "mcw-astriq.desktop")], check=True)
subprocess.run(["bash", "-n", str(stage / "AppRun")], check=True)
env.update(ARCH="x86_64", VERSION=VERSION)
artifact = root / "dist" / ARTIFACT_NAME
subprocess.run(
    [
        str(tools / "appimagetool-x86_64.AppImage"),
        "--appimage-extract-and-run",
        "--no-appstream",
        "--runtime-file",
        str(tools / "runtime-x86_64"),
        str(stage),
        str(artifact),
    ],
    env=env,
    check=True,
)
sha = hashlib.sha256(artifact.read_bytes()).hexdigest()
(artifact.parent / (artifact.name + ".sha256")).write_text(sha + "  " + artifact.name + "\n")
print("Personal use only. This image includes proprietary Virtual Desktop libraries. Do not redistribute.")
print(json.dumps({"artifact": str(artifact), "sha256": sha, "bytes": artifact.stat().st_size}))
