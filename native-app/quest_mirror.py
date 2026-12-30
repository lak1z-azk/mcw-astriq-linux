"""User-initiated Quest video mirroring. No network scans or remote controls."""

import ipaddress
import os
from pathlib import Path
import re
import sys
from PySide6.QtCore import QProcess, QProcessEnvironment, QSettings, QTimer
from PySide6.QtWidgets import (
    QCheckBox,
    QDialog,
    QHBoxLayout,
    QInputDialog,
    QLabel,
    QLineEdit,
    QMessageBox,
    QPushButton,
    QVBoxLayout,
)

TOOLS = Path(
    os.environ.get(
        "ASTRIQ_MIRROR_DIR",
        Path(__file__).resolve().parents[1] / "build/quest-mirror/scrcpy-linux-x86_64-v5.2",
    )
)


def endpoint(value):
    host, _, port = value.strip().partition(":")
    address = ipaddress.IPv4Address(host)
    if not any(
        address in ipaddress.ip_network(net) for net in ("10.0.0.0/8", "172.16.0.0/12", "192.168.0.0/16")
    ):
        raise ValueError
    number = int(port or "5555")
    if not 1 <= number <= 65535:
        raise ValueError
    return f"{address}:{number}"


def devices(output):
    for line in output.splitlines():
        fields = line.split()
        if len(fields) >= 3 and fields[1] == "device" and re.search(r"\bmodel:\S*quest", line, re.I):
            yield fields[0]


def mirror_args(serial, size, both):
    args = [
        "--serial=" + serial,
        "--no-control",
        "--no-audio",
        "--no-power-on",
        "--max-fps=30",
        "--video-bit-rate=6M",
        "--max-size=1600",
        "--window-title=MCW Astriq • Quest",
    ]
    match = re.search(r"Physical size: (\d+)x(\d+)", size)
    if match and not both:
        width, height = map(int, match.groups())
        if width >= height * 1.5:
            args.append(f"--crop={width // 2 // 2 * 2}:{height}:0:0")
    return args


class QuestMirror(QDialog):
    def __init__(self, parent):
        super().__init__(parent)
        self.setWindowTitle("Mirror Quest • Wi-Fi")
        self.setFixedWidth(510)
        self.settings = QSettings("MCW", "Astriq")
        layout = QVBoxLayout(self)
        layout.setContentsMargins(22, 20, 22, 20)
        layout.setSpacing(12)

        def label(text):
            widget = QLabel(text)
            widget.setWordWrap(True)
            layout.addWidget(widget)
            return widget

        label(
            "Show your headset in a separate window without a Meta login. Video only. Anyone watching can see the headset display."
        )
        label(
            "Use the same trusted Wi-Fi. Leave the address blank for an already connected Quest, or enter its wireless ADB address."
        )
        self.address = QLineEdit(self.settings.value("mirror/address", ""))
        self.address.setPlaceholderText("Quest IP or IP:port")
        layout.addWidget(self.address)
        self.both = QCheckBox("Show full capture (both eyes if available)")
        layout.addWidget(self.both)
        self.actions = []

        def row(items):
            line = QHBoxLayout()
            layout.addLayout(line)
            for title, fn in items:
                b = QPushButton(title)
                b.setAutoDefault(False)
                b.clicked.connect(fn)
                line.addWidget(b)
                self.actions.append(b)

        row([("Start mirror", self.start), ("Pair with code…", self.pair)])
        self.actions[0].setProperty("role", "primary")
        self.status = label(
            "Developer Mode alone does not enable wireless ADB. If available, use Wireless debugging → Pair device with pairing code."
        )
        row([("Set up via USB…", self.usb), ("Meta Casting…", parent.cast_quest)])
        self.stop = QPushButton("Stop mirror")
        self.stop.clicked.connect(self.cancel)
        self.stop.hide()
        layout.addWidget(self.stop)
        self.proc = QProcess(self)
        env = QProcessEnvironment.systemEnvironment()
        if getattr(sys, "frozen", False):
            env.remove("LD_LIBRARY_PATH")
            for key in ("QT_PLUGIN_PATH", "QT_QPA_PLATFORM_PLUGIN_PATH"):
                env.remove(key)
        env.insert("ADB", str(TOOLS / "adb"))
        env.insert("SCRCPY_SERVER_PATH", str(TOOLS / "scrcpy-server"))
        env.insert("SDL_VIDEO_DRIVER", "x11")
        self.proc.setProcessEnvironment(env)
        self.proc.setProcessChannelMode(QProcess.ProcessChannelMode.MergedChannels)
        self.proc.finished.connect(self.process_done)
        self.proc.errorOccurred.connect(self.error)
        self.proc.readyReadStandardOutput.connect(self.read)
        self.timer = QTimer(self, singleShot=True)
        self.timer.timeout.connect(self.timeout)
        self.busy = False

    def idle(self, text):
        self.timer.stop()
        self.status.setText(text)
        self.busy = False
        for widget in [*self.actions, self.address, self.both]:
            widget.setEnabled(True)
        self.stop.hide()

    def run(self, args, callback=None, secret=None):
        self.busy = True
        self.callback = callback
        self.output = ""
        self.cancelled = None
        for widget in [*self.actions, self.address, self.both]:
            widget.setEnabled(False)
        self.stop.show()
        self.stop.setText("Cancel" if callback else "Stop mirror")
        self.status.setText(
            "Connecting… Check your Quest for a permission prompt."
            if callback
            else "Opening Quest view… Close the video window to stop. If the view is cropped, try full capture."
        )
        if callback:
            self.timer.start(25000)
        self.proc.start(str(TOOLS / ("adb" if callback else "scrcpy")), args)
        if secret:
            self.proc.write((secret + "\n").encode())
            self.proc.closeWriteChannel()

    def read(self):
        self.output = (self.output + bytes(self.proc.readAllStandardOutput()).decode(errors="replace"))[
            -8192:
        ]

    def error(self, err):
        if err == QProcess.ProcessError.FailedToStart:
            self.idle("Could not start the bundled mirror tools. Check the Astriq installation.")

    def timeout(self):
        self.cancel("Timed out. Check the Wi-Fi address, port and headset authorization.")

    def cancel(self, reason=None):
        if self.busy:
            self.cancelled = reason or "Stopped."
            self.proc.terminate()
            if not self.proc.waitForFinished(700):
                self.proc.kill()
                self.proc.waitForFinished(500)

    def process_done(self, code, _status):
        self.timer.stop()
        self.read()
        if self.cancelled:
            self.idle(self.cancelled)
        elif self.callback:
            self.callback(code, self.output)
        else:
            self.idle(
                "Mirror closed."
                if not code
                else "Could not mirror. Check headset authorization and try full capture."
            )

    def pair(self):
        value, ok = QInputDialog.getText(self, "Wireless debugging", "Pairing IP:port shown in the headset")
        if not ok:
            return
        try:
            if ":" not in value:
                raise ValueError
            target = endpoint(value)
        except ValueError:
            self.idle("Enter the local pairing IP and port shown on Quest.")
            return
        pin, ok = QInputDialog.getText(
            self, "Pair Quest", "Six-digit pairing code", QLineEdit.EchoMode.Password
        )
        if not ok:
            return
        if not re.fullmatch("[0-9]{6}", pin):
            self.idle("Expected a six-digit code.")
            return

        def paired(code, text):
            if not code and "successfully paired" in text.lower():
                self.address.clear()
                self.idle(
                    "Paired. Click Start mirror. If needed, enter the connection IP:port from Wireless debugging, which differs from the pairing port."
                )
            else:
                self.idle("Pairing failed. Check the pairing port and request a fresh code.")

        self.run(["pair", target], paired, pin)

    def start(self):
        value = self.address.text().strip()
        if not value:
            self.run(["devices", "-l"], self.choose)
            return
        try:
            target = endpoint(value)
        except ValueError:
            self.idle("Enter a private Wi-Fi IPv4 address, optionally followed by :port.")
            return
        self.run(
            ["connect", target],
            lambda *_: self.run(["devices", "-l"], lambda c, t: self.choose(c, t, target)),
        )

    def choose(self, code, text, target=None):
        found = [s for s in devices(text) if not target or s == target]
        if len(found) != 1:
            self.idle(
                "Enter the address of one Quest."
                if len(found) > 1
                else "No authorized Quest found. Check the Wi-Fi debugging port and allow debugging in Quest. If wireless debugging is unavailable, use USB setup."
            )
            return
        serial = found[0]
        if ":" in serial:
            self.address.setText(serial)
            self.settings.setValue("mirror/address", serial)
        self.run(
            ["-s", serial, "shell", "wm", "size"],
            lambda c, t: self.run(mirror_args(serial, t, self.both.isChecked())),
        )

    def usb(self):
        answer = QMessageBox.question(
            self,
            "Enable wireless ADB?",
            "Connect one Quest with a data cable and allow USB debugging. This enables ADB on port 5555 on your network until disabled or the headset restarts. Only use a trusted network. Continue?",
            QMessageBox.StandardButton.Yes | QMessageBox.StandardButton.Cancel,
            QMessageBox.StandardButton.Cancel,
        )
        if answer != QMessageBox.StandardButton.Yes:
            return

        def setup(code, text):
            found = [s for s in devices(text) if ":" not in s and "._adb" not in s]
            if len(found) != 1:
                self.idle("Connect one Quest by USB and allow debugging in the headset.")
                return
            serial = found[0]

            def route(code, text):
                match = re.search(r"\bsrc (\d+\.\d+\.\d+\.\d+)", text)
                try:
                    target = endpoint(match.group(1) if match else "")
                except ValueError:
                    self.idle("Connect Quest to Wi-Fi first.")
                    return

                def enabled(code, text):
                    if code:
                        self.idle("Could not enable wireless debugging.")
                    else:
                        self.address.setText(target)
                        self.settings.setValue("mirror/address", target)
                        self.idle(
                            "Unplug USB, wait a few seconds and click Start mirror. Restart Quest after use to end this debugging session."
                        )

                self.run(["-s", serial, "tcpip", "5555"], enabled)

            self.run(["-s", serial, "shell", "ip", "-4", "route", "show", "dev", "wlan0"], route)

        self.run(["devices", "-l"], setup)
