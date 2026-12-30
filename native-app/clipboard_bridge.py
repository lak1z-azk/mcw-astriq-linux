"""Clipboard access through the existing Qt process; never creates/activates a window."""

import hashlib
import json
import os
import stat
import tempfile
from pathlib import Path
from PySide6.QtCore import QObject, QTimer
from PySide6.QtNetwork import QLocalServer, QLocalSocket
from PySide6.QtWidgets import QApplication

MAX_MESSAGE_BYTES = 2 * 1024 * 1024


class NativeClipboardBridge(QObject):
    def __init__(self, config, parent=None):
        super().__init__(parent)
        key = hashlib.sha256(str(Path(config).resolve()).encode()).hexdigest()[:16]
        self.socket_path = str(Path(tempfile.gettempdir()) / f"vds-clipboard-{os.getuid()}-{key}.sock")
        self.server = QLocalServer(self)
        self.server.setSocketOptions(QLocalServer.SocketOption.UserAccessOption)
        self._connections = {}
        self.requests = 0
        self.failed_requests = 0
        if Path(self.socket_path).exists():
            probe = QLocalSocket()
            probe.connectToServer(self.socket_path)
            if probe.waitForConnected(100):
                probe.disconnectFromServer()
                raise RuntimeError("Native clipboard provider already running")
            if os.lstat(self.socket_path).st_uid != os.getuid():
                raise RuntimeError("Clipboard socket belongs to a different user")
            QLocalServer.removeServer(self.socket_path)
        if not self.server.listen(self.socket_path):
            raise RuntimeError("Could not start native clipboard provider")
        os.chmod(self.socket_path, stat.S_IRUSR | stat.S_IWUSR)
        self.server.newConnection.connect(self._accept)

    def _accept(self):
        while self.server.hasPendingConnections():
            connection = self.server.nextPendingConnection()
            connection._clipboard_buffer = bytearray()
            connection._clipboard_done = False
            timeout = QTimer(connection)
            self._connections[id(connection)] = (connection, timeout)
            timeout.setSingleShot(True)
            timeout.timeout.connect(lambda c=connection: c.abort())
            timeout.start(2000)
            connection.disconnected.connect(lambda c=connection: self._finish(c))
            connection.readyRead.connect(lambda c=connection, t=timeout: self._read(c, t))
            if connection.bytesAvailable():
                self._read(connection, timeout)

    def _finish(self, connection):
        entry = self._connections.pop(id(connection), None)
        if entry is not None:
            entry[1].stop()
            connection.deleteLater()

    def _read(self, connection, timeout):
        if connection._clipboard_done:
            return
        connection._clipboard_buffer.extend(bytes(connection.readAll()))
        if len(connection._clipboard_buffer) > MAX_MESSAGE_BYTES:
            self.failed_requests += 1
            connection.abort()
            return
        if b"\n" not in connection._clipboard_buffer:
            return
        timeout.stop()
        connection._clipboard_done = True
        try:
            request = json.loads(connection._clipboard_buffer.split(b"\n", 1)[0])
            clipboard = QApplication.clipboard()
            command = request.get("command")
            if command == "read":
                response = {"ok": True, "text": clipboard.text()}
            elif command == "write" and isinstance(request.get("text"), str):
                clipboard.setText(request["text"])
                response = {"ok": True}
            else:
                response = {"ok": False}
            self.requests += 1
        except (ValueError, TypeError, AttributeError):
            self.failed_requests += 1
            response = {"ok": False}
        payload = json.dumps(response, ensure_ascii=False).encode("utf-8") + b"\n"
        if len(payload) > MAX_MESSAGE_BYTES:
            payload = b'{"ok":false}\n'
        connection.write(payload)
        connection.flush()
        connection.disconnectFromServer()

    def close(self):
        self.server.close()
        for connection, _ in list(self._connections.values()):
            connection.abort()
