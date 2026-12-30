"""Native Qt Widgets frontend for the local VD Linux streaming backend."""

import hashlib
import json
import os
import signal
import sys
from pathlib import Path
from clipboard_bridge import NativeClipboardBridge
from product import APP_NAME, VERSION, TAGLINE
from theme import apply_style
from layout import NativeLayout
from quest_mirror import QuestMirror

from PySide6 import QtSvg  # noqa: F401 - include the SVG plugin in local AppImages
from PySide6.QtCore import Qt, QTimer, QUrl, QObject, Signal, QProcess, QProcessEnvironment
from PySide6.QtGui import QDesktopServices, QIcon, QAction
from PySide6.QtNetwork import (
    QNetworkAccessManager,
    QNetworkRequest,
    QNetworkProxy,
    QLocalServer,
    QLocalSocket,
)
from PySide6.QtWidgets import (
    QApplication,
    QMainWindow,
    QWidget,
    QHBoxLayout,
    QLabel,
    QComboBox,
    QCheckBox,
    QFileDialog,
    QMessageBox,
    QSystemTrayIcon,
    QMenu,
)

APP_VERSION = VERSION
PLATFORMS = [
    ("meta", "Meta Quest"),
    ("pico", "Pico"),
    ("vive", "Vive"),
    ("google", "Android XR"),
    ("pfd", "Play for Dream"),
    ("apple", "Apple"),
]
CONFIG = Path(os.environ.get("XDG_CONFIG_HOME", str(Path.home() / ".config"))) / "vdstreamer"
DATA = Path(os.environ.get("XDG_DATA_HOME", str(Path.home() / ".local/share"))) / "vdstreamer"


def control_port():
    try:
        value = json.loads((CONFIG / "StreamerSettings.json").read_text()).get("WebUiPort", 38899)
        return int(value) if 1024 <= int(value) <= 65535 else 38899
    except (OSError, ValueError, TypeError):
        return 38899


class Api(QObject):
    status = Signal(dict)
    unavailable = Signal(str)

    def __init__(self):
        super().__init__()
        self.network = QNetworkAccessManager(self)
        self.network.setProxy(QNetworkProxy(QNetworkProxy.ProxyType.NoProxy))
        self.port = control_port()
        self.pending = False
        self.epoch = 0
        self.timer = QTimer(self)
        self.timer.setInterval(1200)
        self.timer.timeout.connect(self.poll)

    def call(self, path, method="GET", body=None, callback=None, quiet=False):
        request = QNetworkRequest(QUrl(f"http://127.0.0.1:{self.port}{path}"))
        request.setTransferTimeout(3500)
        try:
            request.setRawHeader(b"X-VDS-Token", (CONFIG / "api-token").read_bytes().strip())
        except OSError:
            pass
        if body is None:
            reply = self.network.get(request)
        else:
            request.setHeader(QNetworkRequest.KnownHeaders.ContentTypeHeader, "application/json")
            reply = self.network.post(request, json.dumps(body).encode())

        def finished():
            code = reply.attribute(QNetworkRequest.Attribute.HttpStatusCodeAttribute)
            raw = bytes(reply.readAll())
            try:
                payload = json.loads(raw) if raw else {}
            except (ValueError, UnicodeError):
                payload = {}
            ok = code is not None and 200 <= int(code) < 300
            error = "" if ok else payload.get("error", reply.errorString())
            if callback:
                callback(ok, payload, error)
            if not ok and not quiet:
                self.unavailable.emit(error)
            reply.deleteLater()

        reply.finished.connect(finished)

    def poll(self):
        if self.pending:
            return
        self.pending = True
        epoch = self.epoch

        def done(ok, payload, error):
            self.pending = False
            if epoch != self.epoch:
                return
            if ok:
                self.status.emit(payload)
            else:
                self.unavailable.emit(error)

        self.call("/api/status", callback=done, quiet=True)


class Window(NativeLayout, QMainWindow):
    def __init__(self, backend, icon):
        super().__init__()
        self.backend = backend
        self.api = Api()
        self.state = {}
        self.ready = False
        self.stopped = False
        self.closing = False
        self.booting = False
        self.attached = False
        self.syncing = False
        self.audio_mode_pending = False
        self.audio_mode_failed = False
        self.dirty = set()
        self.account_dirty = set()
        self.guards = {}
        self.account_guards = {}
        self.fields = {}
        self.groups = {}
        self.save_buttons = {}
        self.page_footers = {}
        self.account_edits = {}
        self.last_logs = None
        self.retries = 0
        self.poll_failures = 0
        self.process = QProcess(self)
        self.process.setProcessChannelMode(QProcess.ProcessChannelMode.MergedChannels)
        self.process.readyReadStandardOutput.connect(self.process_output)
        self.process.finished.connect(self.process_finished)
        self.process.errorOccurred.connect(self.process_error)
        self.setWindowTitle(APP_NAME + " — " + TAGLINE)
        self.setWindowIcon(icon)
        self.resize(1180, 800)
        self.setMinimumSize(920, 640)
        self.setObjectName("nativeWindow")
        self.build_ui(icon)
        self.build_tray(icon)
        self.clipboard_bridge = NativeClipboardBridge(CONFIG, self)
        self.api.status.connect(self.on_status)
        self.api.unavailable.connect(self.on_unavailable)
        self.api.timer.start()
        QTimer.singleShot(0, self.initial_probe)
        self.log_timer = QTimer(self)
        self.log_timer.setInterval(4000)
        self.log_timer.timeout.connect(self.fetch_logs)
        self.log_timer.start()

    def build_tray(self, icon):
        self.tray = None
        if QSystemTrayIcon.isSystemTrayAvailable():
            self.tray = QSystemTrayIcon(icon, self)
            menu = QMenu(self)
            menu.addAction("Open Astriq", self.activate)
            menu.addAction("Quit", self.quit_app)
            self.tray.setContextMenu(menu)
            self.tray.setToolTip(APP_NAME)
            self.tray.activated.connect(
                lambda reason: (
                    self.activate()
                    if reason
                    in (
                        QSystemTrayIcon.ActivationReason.Trigger,
                        QSystemTrayIcon.ActivationReason.DoubleClick,
                    )
                    else None
                )
            )
            self.tray.show()
        exit_action = QAction("Quit", self)
        exit_action.setShortcut("Ctrl+Q")
        exit_action.triggered.connect(self.quit_app)
        self.addAction(exit_action)

    def activate(self):
        self.showNormal()
        self.raise_()
        self.activateWindow()

    def initial_probe(self):
        def done(ok, payload, _error):
            if ok:
                self.attached = True
                self.on_status(payload)
            else:
                self.start_backend()

        self.api.call("/api/status", callback=done, quiet=True)

    def mirror_quest(self):
        if not hasattr(self, "mirror"):
            self.mirror = QuestMirror(self)
        self.mirror.show()
        self.mirror.raise_()
        self.mirror.activateWindow()

    def cast_quest(self):
        url = QUrl("https://horizon.meta.com/casting")
        answer = QMessageBox.information(
            self,
            "Cast Quest to this computer",
            "Open Meta Casting in your browser and sign in with your headset account. "
            "Use the same Wi-Fi network.\n\n"
            "In your Quest, press the Meta button, then select Quick controls → Cast → Web → Next. "
            "Return to Virtual Desktop to show its menus.\n\n"
            "Anyone watching can see headset content. Select Cast → Stop casting to finish.",
            QMessageBox.StandardButton.Open | QMessageBox.StandardButton.Cancel,
        )
        if answer == QMessageBox.StandardButton.Open and not QDesktopServices.openUrl(url):
            QMessageBox.warning(
                self, "Open Meta Casting", "Open this address in your browser: " + url.toString()
            )

    def start_backend(self):
        if self.process.state() != QProcess.ProcessState.NotRunning or self.booting:
            return
        if not self.backend.is_file():
            self.message("The streaming component was not found.", True)
            return
        self.stopped = False
        self.booting = True
        self.ready = False
        self.attached = False
        self.poll_failures = 0
        self.audio_mode_pending = False
        self.audio_mode_failed = False
        self.api.epoch += 1
        environment = QProcessEnvironment.systemEnvironment()
        environment.insert("VDSTREAMER_APPIMAGE", "1")
        environment.insert("VDSTREAMER_NATIVE_GUI", "1")
        environment.insert("VDSTREAMER_CLIPBOARD_SOCKET", self.clipboard_bridge.socket_path)
        # A frozen Python launcher adds its own libraries to LD_LIBRARY_PATH. The .NET
        # child must use the host driver and multimedia libraries rather than Qt's copies.
        original = os.environ.get("LD_LIBRARY_PATH_ORIG")
        if original is not None:
            environment.insert("LD_LIBRARY_PATH", original)
        elif getattr(sys, "frozen", False):
            environment.remove("LD_LIBRARY_PATH")
        for name in ("QT_PLUGIN_PATH", "QT_QPA_PLATFORM_PLUGIN_PATH"):
            environment.remove(name)
        self.process.setProcessEnvironment(environment)
        self.process.setProgram(str(self.backend))
        self.process.setArguments(["run"])
        self.process.start()
        self.badge.setText("Starting…")
        self.set_controls()

    def stop_backend(self):
        self.stopped = True
        self.booting = False
        if self.ready:
            self.action("/api/exit", "Stopping the streamer…")
        elif self.process.state() != QProcess.ProcessState.NotRunning:
            self.process.terminate()
        self.set_controls()

    def restart_backend(self):
        self.stopped = False
        self.retries = 0
        if self.attached:
            self.action("/api/exit", "Restarting the streamer…")
            self.attached = False
            QTimer.singleShot(1000, self.start_backend)
        else:
            self.action("/api/restart", "Restarting the streamer…")

    def process_finished(self, code, _status):
        self.booting = False
        self.ready = False
        self.audio_mode_pending = False
        self.audio_mode_failed = False
        self.api.epoch += 1
        self.badge.setText("Stopped" if self.stopped else "Disconnected")
        self.facts["connection"].setText(self.badge.text())
        if self.closing:
            QTimer.singleShot(0, QApplication.instance().quit)
            return
        if code == 75 and not self.stopped and self.retries < 3:
            self.retries += 1
            QTimer.singleShot(350, self.start_backend)
            return
        if self.attached:
            return
        self.ready = False
        self.set_controls()
        if code != 0 and not self.stopped:
            self.message("The streamer could not start. See Logs for details.", True)

    def process_error(self, error):
        if error == QProcess.ProcessError.FailedToStart:
            self.booting = False
            self.message("The streaming component could not start.", True)
            self.set_controls()

    def process_output(self):
        text = bytes(self.process.readAllStandardOutput()).decode(errors="replace")
        for line in text.splitlines():
            if "#token=" in line:
                line = line.split("#token=")[0] + "[hidden]"
            if "http://127.0.0.1" not in line:
                self.log_view.appendPlainText(line)

    def on_status(self, s):
        if self.closing or self.stopped:
            return
        # An HTTP response from the previous backend may arrive during restart.
        # Readiness must belong to the child that this window currently owns.
        if not self.attached and s.get("processId") != self.process.processId():
            return
        self.state = s
        self.ready = True
        self.booting = False
        self.poll_failures = 0
        connected = s.get("isConnected", False)
        account = any(s.get("accounts", {}).values())
        if connected:
            label = "Connected"
        elif s.get("registrationError"):
            label = "Checking connection"
        elif not account:
            label = "Add an account"
        else:
            label = "Waiting for headset"
        self.badge.setText(label)
        tone = "connected" if connected else "error" if s.get("registrationError") else "idle"
        if self.badge.property("tone") != tone:
            self.badge.setProperty("tone", tone)
            self.badge.style().unpolish(self.badge)
            self.badge.style().polish(self.badge)
        self.facts["connection"].setText(label)
        for key in ("headset", "encoder", "capture", "performance"):
            self.facts[key].setText(str(s.get(key) or "—"))
        xr = s.get("openXR", {})
        self.facts["openXR"].setText(
            xr.get("error")
            or (
                "SteamVR selected"
                if xr.get("selected")
                else "SteamVR detected; selected when starting VR"
                if xr.get("installed")
                else "SteamVR runtime not found"
            )
        )
        vr = s.get("vrBridge", {})
        vr_text = (
            (
                "VR: "
                + str(vr.get("encodedFps", 0))
                + " FPS; stereo frames: "
                + str(vr.get("encodedFrames", 0))
            )
            if vr.get("videoActive")
            else (
                "Waiting for SteamVR frames; Quest tracking active"
                if vr.get("headTracked")
                else "Waiting for Quest tracking"
            )
            if vr.get("enabled")
            else "Disabled"
        )
        self.facts["vr"].setText(
            "SteamVR blocked the VR add-on after a crash"
            if s.get("vrDriverBlocked")
            else vr.get("error") or s.get("vrDriverError") or s.get("vrLaunchError") or vr_text
        )
        self.facts["height"].setText(
            (
                str(vr.get("headHeightMeters", 0))
                + " m; floor offset "
                + str(vr.get("floorOffsetMeters", 0))
                + " m"
            )
            if vr.get("headTracked")
            else "Waiting for headset tracking"
        )
        self.facts["latency"].setText(f"{s.get('latencyMs', 0)} ms" if connected else "—")
        self.facts["fps"].setText(str(vr.get("encodedFps", 0)) + " FPS" if vr.get("videoActive") else "—")
        for key, value in self.diagnostic_facts.items():
            value.setText(self.facts[key].text())
        self.connection_note.setText(
            s.get("registrationError")
            or (
                "Desktop streaming is active. Click in the headset to take control."
                if connected
                else "Select this computer in Virtual Desktop on your Quest and press Connect."
                if account
                else "Enter your Meta username in the Accounts tab."
            )
        )
        self.syncing = True
        for key, value in s.get("settings", {}).items():
            if key not in self.fields or key in self.dirty:
                continue
            if key in self.guards:
                if value != self.guards[key]:
                    continue
                self.guards.pop(key)
            self.put_value(self.fields[key], value)
        for key, value in s.get("accounts", {}).items():
            if key in self.account_dirty or key not in self.account_edits:
                continue
            value = value or ""
            if key in self.account_guards:
                if value != self.account_guards[key]:
                    continue
                self.account_guards.pop(key)
            self.account_edits[key].setText(value)
        self.syncing = False
        self.render_pairing(s.get("pairingRequests", []))
        self.set_controls()
        self.apply_audio_mode()
        if not getattr(self, "encoders_loaded", False):
            self.load_encoders()

    def on_unavailable(self, _error):
        self.poll_failures += 1
        if self.poll_failures < 2 and self.ready:
            return
        self.ready = False
        if not self.booting:
            self.badge.setText("Stopped" if self.stopped else "Disconnected")
            self.facts["connection"].setText(self.badge.text())
        self.set_controls()

    def set_controls(self):
        self.start_button.setEnabled(not self.ready and not self.booting)
        self.stop_button.setEnabled(self.ready or self.booting)
        self.restart_button.setEnabled(self.ready)
        self.disconnect_button.setEnabled(self.ready and self.state.get("isConnected", False))
        for group, b in self.save_buttons.items():
            b.setEnabled(
                self.ready
                and bool(self.dirty & self.groups[group])
                and not (group == "settings" and self.audio_mode_pending)
            )
        self.account_save.setEnabled(self.ready and bool(self.account_dirty))
        if hasattr(self, "settings_note"):
            self.settings_note.setText(
                "Applying audio mode…"
                if self.audio_mode_pending
                else str(len(self.dirty)) + " unsaved changes"
                if self.dirty
                else "Your settings are up to date."
            )
        if self.dirty or self.account_dirty:
            self.statusBar().showMessage("Unsaved changes")
        elif self.ready:
            self.statusBar().showMessage("Ready")

    def mark_dirty(self, key):
        if self.syncing:
            return
        self.dirty.add(key)
        if key == "headsetOnlyAudio":
            self.audio_mode_failed = False
            self.apply_audio_mode()
        self.set_controls()

    def apply_audio_mode(self):
        key = "headsetOnlyAudio"
        if not self.ready or self.audio_mode_pending or self.audio_mode_failed or key not in self.dirty:
            return
        value = self.value(self.fields[key])
        self.audio_mode_pending = True
        epoch = self.api.epoch
        self.set_controls()

        def done(ok, _payload, error):
            if epoch != self.api.epoch:
                return
            self.audio_mode_pending = False
            if ok:
                self.guards[key] = value
                if self.value(self.fields[key]) == value:
                    self.dirty.discard(key)
                self.message(
                    "Audio plays on the headset only."
                    if value
                    else "Audio plays on PC headphones and the headset."
                )
                self.apply_audio_mode()  # A newer toggle may have arrived while saving.
                self.api.poll()
            else:
                self.audio_mode_failed = True
                self.message("Could not change audio mode: " + error, True)
            self.set_controls()

        self.api.call("/api/settings", "POST", {key: value}, done, quiet=True)

    def mark_account(self, key):
        if not self.syncing:
            self.account_dirty.add(key)
            self.set_controls()

    def value(self, w):
        if isinstance(w, QCheckBox):
            return w.isChecked()
        if isinstance(w, QComboBox):
            return w.currentData()
        return w.value()

    def put_value(self, w, value):
        if isinstance(w, QCheckBox):
            w.setChecked(bool(value))
        elif isinstance(w, QComboBox):
            index = w.findData(value)
            if index < 0:
                w.addItem(str(value), value)
                index = w.count() - 1
            w.setCurrentIndex(index)
        else:
            w.setValue(value)

    def save_group(self, group):
        body = {key: self.value(self.fields[key]) for key in self.groups[group] & self.dirty}
        if not body:
            return
        self.save_buttons[group].setEnabled(False)

        def done(ok, _payload, error):
            if ok:
                for key, value in body.items():
                    self.guards[key] = value
                    if self.value(self.fields[key]) == value:
                        self.dirty.discard(key)
                self.message("Settings saved.")
                self.api.poll()
            else:
                self.message("Could not save: " + error, True)
            self.set_controls()

        self.api.call("/api/settings", "POST", body, done, quiet=True)

    def save_accounts(self):
        self.account_save.setEnabled(False)
        pending = {key: self.account_edits[key].text().strip() for key in self.account_dirty}
        errors = []
        remaining = set(pending)
        for key, value in pending.items():

            def done(ok, _payload, error, k=key, v=value):
                remaining.discard(k)
                if ok:
                    self.account_guards[k] = v
                    if self.account_edits[k].text().strip() == v:
                        self.account_dirty.discard(k)
                else:
                    errors.append(error)
                if not remaining:
                    self.message(
                        "Accounts saved." if not errors else "Could not save: " + errors[0], bool(errors)
                    )
                    self.set_controls()
                    self.api.poll()

            self.api.call(
                "/api/accounts", "POST", {"platform": key, "accountId": value or None}, done, quiet=True
            )

    def action(self, path, text):
        def done(ok, _payload, error):
            self.message(text if ok else "Action failed: " + error, not ok)
            QTimer.singleShot(400, self.api.poll)

        self.api.call(path, "POST", {}, done, quiet=True)

    def message(self, text, error=False):
        self.statusBar().showMessage(text, 9000)
        if error:
            self.log_view.appendPlainText(text)

    def load_encoders(self):
        self.encoders_loaded = True

        def done(ok, items, _error):
            if not ok:
                self.encoders_loaded = False
                return
            ids = {item["id"] for item in items if not item.get("broken")}
            for i in range(1, self.encoder_combo.count()):
                self.encoder_combo.model().item(i).setEnabled(self.encoder_combo.itemData(i) in ids)
            names = list(dict.fromkeys(item["displayName"] for item in items if not item.get("broken")))
            self.encoder_note.setText(
                "Available: " + ", ".join(names) if names else "No compatible video encoder found."
            )

        self.api.call("/api/encoders", callback=done, quiet=True)

    def render_pairing(self, requests):
        signature = tuple(r["id"] for r in requests)
        if signature == getattr(self, "pairing_signature", None):
            return
        self.pairing_signature = signature
        while self.pair_layout.count():
            item = self.pair_layout.takeAt(0)
            if item.widget():
                item.widget().deleteLater()
        for request in requests:
            row = QWidget()
            layout = QHBoxLayout(row)
            label = QLabel(f"{request['platform']} · {request['accountId']}")
            label.setTextFormat(Qt.TextFormat.PlainText)
            layout.addWidget(label)
            layout.addStretch()
            rid = request["id"]
            layout.addWidget(
                self.button(
                    "Allow",
                    lambda _checked=False, k=rid: self.action(
                        "/api/pairing/" + k + "/accept", "Pairing approved."
                    ),
                    True,
                )
            )
            layout.addWidget(
                self.button(
                    "Reject",
                    lambda _checked=False, k=rid: self.action(
                        "/api/pairing/" + k + "/deny", "Pairing rejected."
                    ),
                )
            )
            self.pair_layout.addWidget(row)
        self.pair_box.setVisible(bool(requests))

    def fetch_logs(self):
        if not self.ready:
            return

        def done(ok, payload, _error):
            if not ok:
                return
            text = "\n".join(payload.get("lines", []))
            if text == self.last_logs:
                return
            self.last_logs = text
            scroll = self.log_view.verticalScrollBar()
            at_end = scroll.value() >= scroll.maximum() - 5
            self.log_view.setPlainText(text)
            if at_end:
                scroll.setValue(scroll.maximum())

        self.api.call("/api/logs", callback=done, quiet=True)

    def export_logs(self):
        name, _ = QFileDialog.getSaveFileName(
            self, "Export log", str(Path.home() / "astriq-log.txt"), "Text files (*.txt)"
        )
        if name:
            try:
                Path(name).write_text(self.log_view.toPlainText())
                self.message("Log exported.")
            except OSError as ex:
                self.message(str(ex), True)

    def about(self):
        QMessageBox.about(
            self,
            "About " + APP_NAME,
            f"{APP_NAME} {VERSION}\n{TAGLINE}\n\n"
            "A native Linux streamer compatible with the Virtual Desktop app on Meta Quest.\n"
            "Desktop video, PC VR, system audio and headset microphone.\n\n"
            "Built on cudanexus/vd-streamer-linux with an MCW Linux SteamVR bridge.\n"
            "Independent project; not an official Virtual Desktop release.\n\n"
            "MCW Dark Tech · Native Qt interface",
        )

    def closeEvent(self, event):
        if self.closing:
            event.accept()
            return
        if self.tray is not None:
            self.hide()
            event.ignore()
        else:
            event.ignore()
            self.quit_app()

    def quit_app(self):
        if self.closing:
            return
        if hasattr(self, "mirror"):
            self.mirror.cancel()
        self.closing = True
        self.stopped = True
        if self.tray:
            self.tray.hide()
        self.api.timer.stop()
        self.log_timer.stop()
        if self.ready:
            self.api.call("/api/exit", "POST", {}, quiet=True)
        elif self.process.state() != QProcess.ProcessState.NotRunning:
            self.process.terminate()
        if self.process.state() == QProcess.ProcessState.NotRunning:
            QTimer.singleShot(500, QApplication.instance().quit)
        else:
            QTimer.singleShot(4500, self.force_quit)

    def force_quit(self):
        if self.process.state() != QProcess.ProcessState.NotRunning:
            self.process.kill()
            self.process.waitForFinished(1500)
        QApplication.instance().quit()


def instance_server(app, window_factory):
    identity = hashlib.sha256((str(CONFIG.resolve()) + "|" + str(os.getuid())).encode()).hexdigest()[:20]
    name = "vdstreamer-native-" + identity
    client = QLocalSocket()
    client.connectToServer(name)
    if client.waitForConnected(300):
        client.write(b"activate")
        client.waitForBytesWritten(500)
        client.disconnectFromServer()
        return None, None
    server = QLocalServer()
    server.setSocketOptions(QLocalServer.SocketOption.UserAccessOption)
    if not server.listen(name):
        QLocalServer.removeServer(name)
        if not server.listen(name):
            raise RuntimeError("Could not open the application window.")
    window = window_factory()

    def incoming():
        while server.hasPendingConnections():
            connection = server.nextPendingConnection()
            connection.readyRead.connect(lambda c=connection: (c.readAll(), window.activate()))
            connection.disconnected.connect(connection.deleteLater)
            window.activate()

    server.newConnection.connect(incoming)
    return server, window


def main():
    app = QApplication(sys.argv)
    app.setApplicationName(APP_NAME)
    app.setOrganizationName("MCW")
    app.setApplicationVersion(APP_VERSION)
    apply_style(app)
    icon_path = os.environ.get(
        "VDSTREAMER_ICON",
        str(Path(getattr(sys, "_MEIPASS", str(Path(__file__).resolve().parent))) / "assets/astriq.svg"),
    )
    icon = QIcon(icon_path)
    backend = Path(
        os.environ.get(
            "VDSTREAMER_BACKEND",
            str(Path(__file__).resolve().parent.parent / "build/publish-native/vdstreamer"),
        )
    )
    server, window = instance_server(app, lambda: Window(backend, icon))
    if window is None:
        return 0
    window.show()
    signal.signal(signal.SIGTERM, lambda *_: window.quit_app())
    signal.signal(signal.SIGINT, lambda *_: window.quit_app())
    heartbeat = QTimer()
    heartbeat.timeout.connect(lambda: None)
    heartbeat.start(300)
    result = app.exec()
    if window.process.state() != QProcess.ProcessState.NotRunning:
        window.process.terminate()
        if not window.process.waitForFinished(2000):
            window.process.kill()
            window.process.waitForFinished(1000)
    server.close()
    return result


if __name__ == "__main__":
    raise SystemExit(main())
