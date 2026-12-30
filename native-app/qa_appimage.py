from product import APP_NAME, VERSION, ARTIFACT_NAME
import os, json, subprocess, time, urllib.request, urllib.error, signal, re, hashlib
from pathlib import Path

ROOT = Path(__file__).resolve().parent.parent
QA = ROOT / ("native-app/qa-appimage-astriq-" + VERSION)
QA.mkdir(exist_ok=True)
for d in ("config/vdstreamer", "data", "runtime", "bin"):
    (QA / d).mkdir(parents=True, exist_ok=True)
(QA / "runtime").chmod(0o700)
(QA / "config/vdstreamer/StreamerSettings.json").write_text(
    json.dumps(
        {
            "WebUiPort": 39099,
            "AllowRemoteConnections": False,
            "EncryptLocalTraffic": True,
            "HeadsetOnlyAudio": False,
            "AutoSelectMicrophone": False,
        }
    )
)
xdg = QA / "bin/xdg-open"
xdg.write_text('#!/bin/sh\ntouch "' + str(QA / "browser-invoked") + '"\n')
xdg.chmod(0o755)
env = os.environ.copy()
env.update(
    XDG_CONFIG_HOME=str(QA / "config"),
    XDG_DATA_HOME=str(QA / "data"),
    XDG_RUNTIME_DIR=str(QA / "runtime"),
    PATH=str(QA / "bin") + ":" + env["PATH"],
)
app = ROOT / "dist" / ARTIFACT_NAME


def windows():
    return {
        line.split(None, 4)[0]: line
        for line in subprocess.check_output(["wmctrl", "-lp"], text=True).splitlines()
    }


before = windows()


def api(path):
    token = (QA / "config/vdstreamer/api-token").read_text().strip()
    with urllib.request.urlopen(
        urllib.request.Request("http://127.0.0.1:39099" + path, headers={"X-VDS-Token": token}), timeout=2
    ) as response:
        return json.load(response)


p = None
result = {}
assert (
    subprocess.check_output([str(app), "--version"], env=env, text=True, timeout=15).strip()
    == APP_NAME + " " + VERSION
)
result["product_cli_version_verified"] = True

with (QA / "launch.log").open("w") as log:
    try:
        p = subprocess.Popen(
            [str(app)], env=env, stdout=log, stderr=subprocess.STDOUT, start_new_session=True
        )
        deadline = time.monotonic() + 35
        window = None
        state = None
        while time.monotonic() < deadline:
            if p.poll() is not None:
                raise RuntimeError("AppImage exited; inspect launch.log")
            visible = {
                key: value for key, value in windows().items() if key not in before and APP_NAME in value
            }
            try:
                state = api("/api/status")
            except (OSError, ValueError):
                state = None
            if visible and state is not None:
                window = next(iter(visible))
                break
            time.sleep(0.15)
        assert window and state, "No visible native window or backend"
        result["visible_native_window"] = window
        assert (
            "mcw-astriq" in subprocess.check_output(["xprop", "-id", window, "WM_CLASS"], text=True).lower()
        )
        result["native_window_brand_and_launcher_class_verified"] = True

        assert state["vendorVersion"] == "1.34.25.0"
        result["fuse_appimage_backend_ready"] = True
        assert state["version"] == VERSION + ".0"
        assert state["settings"]["headsetOnlyAudio"] is False
        backend_dir = Path("/proc/" + str(state["processId"]) + "/exe").resolve().parent
        assert (
            hashlib.sha256((backend_dir / "vdstreamer.dll").read_bytes()).digest()
            == hashlib.sha256((ROOT / "build/publish-native/vdstreamer.dll").read_bytes()).digest()
        )
        result["packaged_backend_matches_tested_audio_backend"] = True
        result["default_pc_and_headset_audio"] = True

        # Read only the one non-secret environment variable needed to verify packaging.
        backend_env = dict(
            item.split("=", 1)
            for item in Path("/proc/" + str(state["processId"]) + "/environ").read_text().split("\0")
            if "=" in item
        )
        clipboard_socket = Path(backend_env["VDSTREAMER_CLIPBOARD_SOCKET"])
        assert clipboard_socket.exists() and clipboard_socket.stat().st_mode & 0o077 == 0
        result["private_native_clipboard_provider_ready"] = True

        assert state["canLaunchSteamVR"] is True and state["hasVR"] is False
        result["manual_steamvr_capability_only"] = True
        assert not any(state["accounts"].values())
        assert not (QA / "browser-invoked").exists()
        result["no_browser_opened"] = True
        try:
            urllib.request.urlopen("http://127.0.0.1:39099/", timeout=2)
            raise AssertionError("HTML served")
        except urllib.error.HTTPError as ex:
            assert ex.code == 404
        result["no_html_ui"] = True
        time.sleep(2.5)  # Allow the native status poll to paint the ready state.
        subprocess.run(
            ["magick", "import", "-window", window, str(QA / "native-window.png")], check=True, timeout=10
        )
        result["native_window_screenshot"] = "native-window.png"
        assert "Could not register app ID" not in (QA / "launch.log").read_text()
        result["host_portal_identity_registered_once"] = True
        second = subprocess.run([str(app)], env=env, stdout=log, stderr=subprocess.STDOUT, timeout=15)
        assert second.returncode == 0 and p.poll() is None
        current = {key: value for key, value in windows().items() if key not in before and APP_NAME in value}
        assert len(current) == 1, current
        result["second_launch_activates_existing_window"] = True
        prop = subprocess.check_output(["xprop", "-id", window, "_NET_WM_PID"], text=True)
        gui_pid = int(re.search(r"=\s*(\d+)", prop).group(1))
        os.kill(gui_pid, signal.SIGTERM)
        assert p.wait(timeout=15) == 0
        p = None
        try:
            api("/api/status")
            raise AssertionError("Backend still running after GUI exit")
        except OSError:
            pass
        result["closing_gui_stops_backend"] = True
    finally:
        if p is not None and p.poll() is None:
            os.killpg(p.pid, signal.SIGTERM)
            try:
                p.wait(timeout=10)
            except subprocess.TimeoutExpired:
                os.killpg(p.pid, signal.SIGKILL)
                p.wait()
result["sha256"] = hashlib.sha256(app.read_bytes()).hexdigest()
result["bytes"] = app.stat().st_size
(QA / "result.json").write_text(json.dumps(result, indent=2) + "\n")
print(json.dumps(result, indent=2))
