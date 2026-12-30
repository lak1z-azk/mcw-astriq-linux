import os, tempfile, time
from pathlib import Path
from unittest.mock import patch

os.environ["QT_QPA_PLATFORM"] = "offscreen"
import quest_mirror as qm
from PySide6.QtWidgets import QApplication, QWidget, QInputDialog
from PySide6.QtTest import QTest

app = QApplication([])


def wait():
    timeout = time.monotonic() + 5
    while m.busy and time.monotonic() < timeout:
        QTest.qWait(20)
    assert not m.busy, m.status.text()


with tempfile.TemporaryDirectory() as tmp:
    os.environ["XDG_CONFIG_HOME"] = tmp
    qm.TOOLS = Path(tmp)
    for name, script in [
        (
            "adb",
            """case "$1" in
    devices) echo '192.168.1.33:5555 device product:hollywood model:Quest_2 device:hollywood';;
    pair) read code; test "$code" = 123456 && echo 'Successfully paired';;
    -s) echo 'Physical size: 3664x1920';;
    esac""",
        ),
        ("scrcpy", 'echo "$@" > "' + tmp + '/args"'),
    ]:
        path = qm.TOOLS / name
        path.write_text("#!/bin/sh\n" + script + "\n")
        path.chmod(0o755)
    parent = QWidget()
    parent.cast_quest = lambda: None
    m = qm.QuestMirror(parent)
    with patch.object(QInputDialog, "getText", side_effect=[("192.168.1.33:45678", True), ("123456", True)]):
        m.pair()
        wait()
        assert "Paired." in m.status.text(), m.status.text()
    m.start()
    wait()
    args = (qm.TOOLS / "args").read_text()
    assert "--no-control" in args and "--no-audio" in args and "--crop=1832:1920:0:0" in args
    m.both.setChecked(True)
    m.start()
    wait()
    assert "--crop" not in (qm.TOOLS / "args").read_text()
    m.address.setText("192.168.1.42")
    m.start()
    wait()
    assert "No authorized" in m.status.text()
    m.address.setText("8.8.8.8")
    m.start()
    assert not m.busy
    assert not list(qm.devices("abc device model:Phone\nquest unauthorized model:Quest_2"))
    print("Pair, auto, direct, crop, full capture, wrong device and public address checks passed")
