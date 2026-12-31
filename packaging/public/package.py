"""Build a public AppImage locally. Never tags, uploads or publishes files."""

from pathlib import Path
import hashlib, os, shutil, subprocess, json

base = Path(__file__).resolve().parent
root = base.parents[1]
native = root / "native-app"
tools = root / "build/appimage-tools"
stage = root / "build/public.AppDir"
if stage.exists():
    shutil.rmtree(stage)
lib = stage / "usr/lib"
gui = lib / "mcw-astriq"
gui.mkdir(parents=True)
for mod in ("clipboard_bridge", "layout", "main", "product", "theme", "quest_mirror"):
    shutil.copy2(native / (mod + ".py"), gui)
shutil.copytree(native / "assets", gui / "assets")
shutil.copy2(base / "first_run.py", gui)
shutil.copy2(base / "AppRun", stage)
(stage / "AppRun").chmod(0o755)
shutil.copytree(root / "build/publish-native", lib / "vdstreamer")
shutil.copy2(root / "build/vdvr-capture-helper", lib / "vdstreamer")
shutil.copytree(root / "build/openvr-driver", lib / "vdstreamer/openvr-driver")
doc = stage / "usr/share/doc/mcw-astriq"
shutil.copytree(root / "docs/licenses", doc / "licenses")
for file in ("LICENSE", "THIRD_PARTY.md"):
    shutil.copy2(root / file, doc)
nuget = Path(os.environ.get("NUGET_PACKAGES", Path.home() / ".nuget/packages"))
runtime_version = json.loads((lib / "vdstreamer/vdstreamer.runtimeconfig.json").read_text())[
    "runtimeOptions"
]["includedFrameworks"][0]["version"]
runtime = nuget / "microsoft.netcore.app.runtime.linux-x64" / runtime_version
for file in ("LICENSE.TXT", "THIRD-PARTY-NOTICES.TXT"):
    shutil.copy2(runtime / file, doc / "licenses" / ("dotnet-" + file))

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
desktop = (native / "package_local.py").read_text().split('"""[Desktop Entry]', 1)[1].split('"""', 1)[0]
(stage / "mcw-astriq.desktop").write_text("[Desktop Entry]" + desktop)
subprocess.run(["desktop-file-validate", str(stage / "mcw-astriq.desktop")], check=True)
vendor = root / "build/vendor"
if (
    json.loads((vendor / "vendor.json").read_text())["sha256"]
    != "8261b9b4f7fe5d494122a95a702744d1daabf1d01fd181806b838ebaa4221ead"
):
    raise ValueError("Build against the same installer revision as first_run.py.")
blocked = {p.name for p in vendor.glob("*")}
for path in stage.rglob("*"):
    if not path.is_symlink():
        mode = (
            0o755
            if path.is_dir() or path.name in ("AppRun", "vdstreamer", "vdvr-capture-helper", "createdump")
            else 0o644
        )
        path.chmod(mode)
for path in stage.rglob("*"):
    if path.name in blocked:
        framework = runtime / "runtimes/linux-x64/lib/net8.0" / path.name
        if not framework.is_file() or path.read_bytes() != framework.read_bytes():
            raise ValueError(path)
forbidden = [
    p
    for p in stage.rglob("*")
    if p.name in ("api-token", "StreamerSettings.json", "vendor")
    or p.suffix in (".pkg", ".whl", ".tar", ".gz", ".log")
]
if forbidden:
    raise ValueError(forbidden)
artifact = root / "dist/public/MCW-Astriq-1.0.2-x86_64.AppImage"
artifact.parent.mkdir(parents=True, exist_ok=True)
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
    env=dict(os.environ, ARCH="x86_64", VERSION="1.0.2"),
    check=True,
)
digest = hashlib.sha256(artifact.read_bytes()).hexdigest()
Path(str(artifact) + ".sha256").write_text(digest + "  " + artifact.name + "\n")
print(artifact, artifact.stat().st_size, digest)
