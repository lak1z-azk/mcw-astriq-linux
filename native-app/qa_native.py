from product import APP_NAME, VERSION
import os, json, time, sys, urllib.request, urllib.error
from pathlib import Path

ROOT = Path(__file__).resolve().parent.parent
QA = ROOT / ("native-app/qa-source-astriq-" + VERSION)
QA.mkdir(parents=True, exist_ok=True)
for d in ("config/vdstreamer", "data", "runtime", "bin"):
    (QA / d).mkdir(parents=True, exist_ok=True)
(QA / "runtime").chmod(0o700)
config = QA / "config/vdstreamer/StreamerSettings.json"
config.write_text(
    json.dumps(
        {
            "WebUiPort": 38999,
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
steam = QA / "bin/steam"
steam.write_text(
    "#!/usr/bin/python3\nimport sys,json\nwith open("
    + repr(str(QA / "steam-launches.jsonl"))
    + ", 'a') as f:f.write(json.dumps(sys.argv[1:])+'\\n')\n"
)
steam.chmod(0o755)
import tempfile

qa_data = tempfile.TemporaryDirectory(prefix="astriq-", dir="/tmp")  # Keep Unix socket paths under 108 bytes.
os.environ.update(
    QT_QPA_PLATFORM="offscreen",
    XDG_CONFIG_HOME=str(QA / "config"),
    XDG_DATA_HOME=qa_data.name,
    XDG_RUNTIME_DIR=str(QA / "runtime"),
    VDSTREAMER_VENDOR_DIR=str(ROOT / "build/vendor"),
    PATH=str(QA / "bin") + ":" + os.environ["PATH"],
)
from PySide6.QtWidgets import (
    QApplication,
    QStackedWidget,
    QComboBox,
    QLabel,
    QAbstractButton,
    QGroupBox,
    QLineEdit,
)
from PySide6.QtCore import Qt, QProcess
from PySide6.QtGui import QIcon
from PySide6.QtTest import QTest
from main import Window

app = QApplication([])
app.setStyle("Fusion")
from main import apply_style

apply_style(app)
w = Window(ROOT / "build/publish-native/vdstreamer", QIcon(str(ROOT / "native-app/assets/astriq.svg")))
w.show()


def wait(check, description, seconds=15):
    deadline = time.monotonic() + seconds
    while time.monotonic() < deadline:
        QTest.qWait(40)
        if check():
            return
    raise AssertionError("Timeout: " + description)


def status():
    req = urllib.request.Request(
        "http://127.0.0.1:38999/api/status",
        headers={"X-VDS-Token": (QA / "config/vdstreamer/api-token").read_text().strip()},
    )
    with urllib.request.urlopen(req, timeout=3) as response:
        return json.load(response)


def choose(key, value):
    widget = w.fields[key]
    index = widget.findData(value)
    assert index >= 0
    widget.setCurrentIndex(index)


def click(widget):
    QTest.mouseClick(widget, Qt.MouseButton.LeftButton)


result = {}
try:
    wait(lambda: w.ready, "native backend startup")
    state = status()
    assert state["processId"] == w.process.processId()
    w.ready = False
    w.on_status(dict(state, processId=state["processId"] + 1))
    assert not w.ready
    w.on_status(state)
    assert w.ready
    result["stale_backend_status_rejected"] = True
    assert w.stack.count() == 4 and isinstance(w.stack, QStackedWidget)
    result["navigation"] = [b.text() for b in w.nav_buttons.values()]
    assert result["navigation"] == ["Overview", "Accounts", "Settings", "Diagnostics"]
    assert not w.findChildren(QGroupBox)
    assert w.windowTitle().startswith(APP_NAME)
    texts = []
    for item in w.findChildren(QLabel) + w.findChildren(QAbstractButton):
        texts.append(item.text())
    for item in w.findChildren(QGroupBox):
        texts.append(item.title())
    for item in w.findChildren(QLineEdit):
        texts.append(item.placeholderText())
    for item in w.findChildren(QComboBox):
        texts.extend(item.itemText(i) for i in range(item.count()))
    assert not any(any(c in text for c in "ąčęėįšųūžĄČĘĖĮŠŲŪŽ") for text in texts)
    assert not any(word in " ".join(texts) for word in ["patvirtintas", "atmestas", "neoficialus"])
    from theme import TOKENS
    from PySide6.QtGui import QPalette

    assert app.palette().color(QPalette.ColorRole.Window).name().lower() == TOKENS["bg"].lower()
    result["english_interface_and_mcW_brand_verified"] = True
    result["mcw_dark_tech_palette_verified"] = True

    assert not (QA / "browser-invoked").exists()
    result["no_browser_invocation"] = True
    from unittest.mock import patch
    from main import QMessageBox

    cast = next(b for b in w.findChildren(QAbstractButton) if b.text() == "Mirror Quest…")
    click(cast)
    assert w.mirror.isVisible() and not w.mirror.busy
    cast = next(b for b in w.mirror.actions if b.text() == "Meta Casting…")
    with (
        patch("main.QMessageBox.information", return_value=QMessageBox.StandardButton.Cancel) as prompt,
        patch("main.QDesktopServices.openUrl", return_value=True) as opened,
    ):
        click(cast)
        opened.assert_not_called()
        prompt.return_value = QMessageBox.StandardButton.Open
        click(cast)
        opened.assert_called_once()
        assert opened.call_args.args[0].toString() == "https://horizon.meta.com/casting"
    w.mirror.hide()
    result["cast_requires_user_action"] = True
    assert status()["canLaunchSteamVR"] is True
    assert status()["hasVR"] is False
    result["steamvr_launch_capability_without_fake_vr_support"] = True
    try:
        urllib.request.urlopen("http://127.0.0.1:38999/", timeout=3)
        raise AssertionError("HTML endpoint is still served")
    except urllib.error.HTTPError as error:
        assert error.code == 404
    result["html_endpoint_removed"] = True
    for width, height in [(1180, 800), (920, 640)]:
        w.resize(width, height)
        for page in ["overview", "accounts", "settings", "diagnostics"]:
            w.navigate(page)
            QTest.qWait(100)
            w.grab().save(str(QA / (f"{width}x{height}-{page}.png")))
        for section in ["video", "audio", "connection"]:
            w.jump_to_setting(section)
            QTest.qWait(100)
            w.grab().save(str(QA / (f"{width}x{height}-settings-{section}.png")))
    w.resize(1180, 800)
    result["sidebar_and_unified_settings_rendered_at_two_sizes"] = True
    result["no_groupbox_border_titles"] = True
    w.navigate("settings")
    choose("preferredCodec", "hevc")
    choose("maxFramerate", 60)
    w.fields["monitorCount"].setValue(2)
    click(w.save_buttons["settings"])
    wait(lambda: not w.dirty, "video save")
    s = status()["settings"]
    assert s["preferredCodec"] == "hevc" and s["maxFramerate"] == 60 and s["monitorCount"] == 2
    result["video_choices_persisted"] = True
    w.navigate("accounts")
    edit = w.account_edits["meta"]
    edit.setFocus()
    QTest.keyClicks(edit, "qa-unsaved-draft")
    QTest.qWait(2700)
    assert edit.text() == "qa-unsaved-draft"
    result["unsaved_account_survives_poll"] = True
    edit.selectAll()
    QTest.keyClick(edit, Qt.Key.Key_Backspace)
    click(w.account_save)
    wait(lambda: not w.account_dirty, "empty account save")
    assert status()["accounts"]["meta"] is None
    result["account_save_and_clear"] = True
    w.navigate("settings")
    w.fields["streamAudio"].setChecked(False)
    click(w.save_buttons["settings"])
    wait(lambda: not w.dirty, "audio save")
    assert status()["settings"]["streamAudio"] is False
    result["audio_setting_persisted"] = True
    assert status()["settings"]["headsetOnlyAudio"] is False
    audio_pid = w.process.processId()
    for selected in (True, False):
        w.fields["headsetOnlyAudio"].setChecked(selected)
        wait(lambda: not w.dirty and not w.audio_mode_pending, "live audio mode autosave")
        assert status()["settings"]["headsetOnlyAudio"] is selected
        assert w.process.processId() == audio_pid
    # Rapid changes are serialized and converge to the latest checkbox value.
    for selected in (True, False, True, False):
        w.fields["headsetOnlyAudio"].setChecked(selected)
    wait(lambda: not w.dirty and not w.audio_mode_pending, "rapid live audio changes")
    assert status()["settings"]["headsetOnlyAudio"] is False
    result["default_pc_and_headset_audio"] = True
    result["headset_only_checkbox_saves_immediately_without_restart"] = True
    result["rapid_audio_toggles_converge_to_latest_choice"] = True

    w.navigate("settings")
    w.fields["adaptiveBitrate"].setChecked(False)
    click(w.save_buttons["settings"])
    wait(lambda: not w.dirty, "network save")
    assert status()["settings"]["adaptiveBitrate"] is False
    result["network_setting_persisted"] = True
    w.fields["desktopInputEnabled"].setChecked(False)
    click(w.save_buttons["settings"])
    wait(lambda: not w.dirty, "desktop input disable")
    assert status()["settings"]["desktopInputEnabled"] is False
    w.fields["desktopInputEnabled"].setChecked(True)
    click(w.save_buttons["settings"])
    wait(lambda: not w.dirty, "desktop input enable")
    assert status()["environment"]["physicalMousePriority"] is True
    result["desktop_input_toggle_and_physical_mouse_guard"] = True
    assert status()["advertisedOS"] == "MacOS"
    w.fields["steamVRMenuCompatibility"].setChecked(True)
    click(w.save_buttons["settings"])
    wait(lambda: not w.dirty, "menu compatibility save")
    assert status()["advertisedOS"] == "Windows" and status()["hasVR"] is False
    result["menu_compatibility_windows_without_fake_vr"] = True
    w.fields["steamVRMenuCompatibility"].setChecked(False)
    click(w.save_buttons["settings"])
    wait(lambda: not w.dirty, "menu compatibility rollback")
    assert status()["advertisedOS"] == "MacOS"
    result["menu_compatibility_can_be_reverted"] = True
    w.fields["steamVRBridgeEnabled"].setChecked(True)
    click(w.save_buttons["settings"])
    wait(lambda: not w.dirty, "VR bridge setting save")
    assert status()["advertisedOS"] == "Windows" and status()["hasVR"] is False
    result["vr_bridge_setting_does_not_claim_active_vr"] = True
    w.fields["steamVRMenuCompatibility"].setChecked(True)
    click(w.save_buttons["settings"])
    wait(lambda: not w.dirty, "compatibility restore")

    w.navigate("overview")
    old_pid = w.process.processId()
    click(w.restart_button)
    wait(
        lambda: w.process.processId() != old_pid and w.process.processId() != 0 and w.ready,
        "native restart",
        20,
    )
    assert status()["settings"]["preferredCodec"] == "hevc"
    assert status()["advertisedOS"] == "Windows"
    result["restart_preserves_settings"] = True
    assert (
        status()["vrBridge"]["enabled"] is True
        and status()["hasVR"] is False
        and status()["vrBridge"]["encodedFrames"] == 0
    )
    result["enabled_bridge_waits_for_driver_readiness"] = True
    click(w.stop_button)
    wait(lambda: w.process.state() == QProcess.ProcessState.NotRunning and not w.ready, "native stop")
    result["stop_button_stops_backend"] = True
    click(w.start_button)
    wait(lambda: w.ready and w.process.processId() != 0, "native start")
    result["start_button_starts_backend"] = True
    assert not (QA / "browser-invoked").exists()
    assert not any("QtWebEngine" in x for x in sys.modules)
    result["no_webview_modules"] = True
    capture = dict(w.state)
    w.on_status(dict(capture, isConnected=True))
    w.on_status(dict(capture, isConnected=True))
    QTest.qWait(250)
    assert not (QA / "steam-launches.jsonl").exists()
    result["no_automatic_steamvr_launch"] = True
    w.on_status(dict(capture, isConnected=False))


finally:
    w.quit_app()
    wait(lambda: w.process.state() == QProcess.ProcessState.NotRunning, "native shutdown", 10)
    w.closing = True
    w.close()
    QTest.qWait(200)
    result["backend_closed_on_exit"] = True
(QA / "result.json").write_text(json.dumps(result, indent=2, ensure_ascii=False) + "\n")
print(json.dumps(result, indent=2, ensure_ascii=False))
