"""Native MCW Astriq workspace: sidebar, overview, accounts, settings and diagnostics."""

from pathlib import Path
import sys
from PySide6.QtCore import Qt, QSize
from PySide6.QtGui import QIcon
from PySide6.QtWidgets import (
    QWidget,
    QFrame,
    QVBoxLayout,
    QHBoxLayout,
    QGridLayout,
    QLabel,
    QPushButton,
    QToolButton,
    QButtonGroup,
    QStackedWidget,
    QScrollArea,
    QLineEdit,
    QComboBox,
    QSpinBox,
    QDoubleSpinBox,
    QCheckBox,
    QPlainTextEdit,
)
from product import APP_NAME, VERSION
from theme import Fonts

PAGES = [
    ("overview", "Overview"),
    ("accounts", "Accounts"),
    ("settings", "Settings"),
    ("diagnostics", "Diagnostics"),
]
PLATFORMS = [
    ("pico", "Pico"),
    ("vive", "Vive"),
    ("google", "Android XR"),
    ("pfd", "Play for Dream"),
    ("apple", "Apple"),
]
ASSETS = Path(getattr(sys, "_MEIPASS", str(Path(__file__).resolve().parent))) / "assets"


class NativeLayout:
    def button(self, text, action, primary=False):
        b = QPushButton(text)
        if primary:
            b.setProperty("role", "primary")
        b.clicked.connect(action)
        return b

    def text(self, text, role="body", wrap=False):
        label = QLabel(text)
        label.setProperty("role", role)
        label.setTextFormat(Qt.TextFormat.PlainText)
        label.setWordWrap(wrap)
        return label

    def hint(self, text):
        return self.text(text, "muted", True)

    def panel(self, parent, title=None, description=None):
        frame = QFrame()
        frame.setProperty("role", "panel")
        layout = QVBoxLayout(frame)
        layout.setContentsMargins(18, 16, 18, 16)
        layout.setSpacing(12)
        if title:
            layout.addWidget(self.text(title, "panelTitle"))
        if description:
            layout.addWidget(self.hint(description))
        if isinstance(parent, QHBoxLayout):
            parent.addWidget(frame, 1)
        else:
            parent.addWidget(frame)
        return layout

    def page(self, key, title, description):
        page = QWidget()
        page.setObjectName("workspacePage")
        outer = QVBoxLayout(page)
        outer.setContentsMargins(0, 0, 0, 0)
        outer.setSpacing(0)
        area = QScrollArea()
        area.setWidgetResizable(True)
        area.setHorizontalScrollBarPolicy(Qt.ScrollBarPolicy.ScrollBarAlwaysOff)
        content = QWidget()
        content.setObjectName("pageContent")
        layout = QVBoxLayout(content)
        layout.setContentsMargins(28, 24, 28, 24)
        layout.setSpacing(18)
        heading = QVBoxLayout()
        heading.setSpacing(5)
        heading.addWidget(self.text(title, "pageTitle"))
        heading.addWidget(self.hint(description))
        layout.addLayout(heading)
        area.setWidget(content)
        outer.addWidget(area, 1)
        footer = QFrame()
        footer.setObjectName("pageFooter")
        row = QHBoxLayout(footer)
        row.setContentsMargins(28, 12, 28, 12)
        footer.hide()
        outer.addWidget(footer)
        self.page_footers[id(layout)] = (footer, row)
        self.stack.addWidget(page)
        self.page_areas[key] = area
        self.page_shells[key] = outer
        return layout

    def navigate(self, key):
        index = next(i for i, item in enumerate(PAGES) if item[0] == key)
        self.stack.setCurrentIndex(index)
        self.nav_buttons[key].setChecked(True)
        self.breadcrumb.setText("WORKSPACE  /  " + dict(PAGES)[key].upper())

    def details(self, layout, key, title, destination=None):
        row = QHBoxLayout()
        row.setSpacing(14)
        label = self.text(title, "muted")
        label.setMinimumWidth(85)
        value = self.text("—", "readout", True)
        value.setFont(Fonts.mono_font())
        value.setTextInteractionFlags(Qt.TextInteractionFlag.TextSelectableByMouse)
        row.addWidget(label, 0, Qt.AlignmentFlag.AlignTop)
        row.addWidget(value, 1)
        layout.addLayout(row)
        (self.facts if destination is None else destination)[key] = value
        return value

    def add_control(
        self, grid, row, col, key, title, choices=None, kind="combo", minimum=0, maximum=100, span=1
    ):
        cell = QWidget()
        body = QVBoxLayout(cell)
        body.setContentsMargins(0, 0, 0, 0)
        body.setSpacing(7)
        body.addWidget(self.text(title, "fieldLabel"))
        if kind == "int":
            widget = QSpinBox()
            widget.setRange(minimum, maximum)
            widget.valueChanged.connect(lambda _v, k=key: self.mark_dirty(k))
        elif kind == "float":
            widget = QDoubleSpinBox()
            widget.setRange(minimum, maximum)
            widget.setDecimals(2)
            widget.setSingleStep(0.25)
            widget.valueChanged.connect(lambda _v, k=key: self.mark_dirty(k))
        else:
            widget = QComboBox()
            for value, label in choices:
                widget.addItem(label, value)
            widget.currentIndexChanged.connect(lambda _v, k=key: self.mark_dirty(k))
        widget.setObjectName(key)
        widget.setAccessibleName(title)
        body.addWidget(widget)
        grid.addWidget(cell, row, col, 1, span)
        self.fields[key] = widget
        self.groups.setdefault("settings", set()).add(key)
        return widget

    def add_switch(self, parent, key, title, description):
        frame = QFrame()
        frame.setProperty("role", "settingRow")
        row = QHBoxLayout(frame)
        row.setContentsMargins(0, 7, 0, 7)
        row.setSpacing(18)
        captions = QVBoxLayout()
        captions.setSpacing(4)
        captions.addWidget(self.text(title, "fieldLabel"))
        captions.addWidget(self.hint(description))
        row.addLayout(captions, 1)
        switch = QCheckBox()
        switch.setObjectName(key)
        switch.setProperty("role", "switch")
        switch.setAccessibleName(title)
        switch.setToolTip(title)
        switch.setFixedSize(40, 26)
        switch.toggled.connect(lambda _v, k=key: self.mark_dirty(k))
        row.addWidget(switch, 0, Qt.AlignmentFlag.AlignVCenter)
        parent.addWidget(frame)
        self.fields[key] = switch
        self.groups.setdefault("settings", set()).add(key)
        return switch

    def divider(self, layout):
        line = QFrame()
        line.setObjectName("separator")
        line.setFixedHeight(1)
        layout.addWidget(line)

    def collapsible(self, parent, title):
        button = QToolButton()
        button.setText(title)
        button.setCheckable(True)
        button.setToolButtonStyle(Qt.ToolButtonStyle.ToolButtonTextBesideIcon)
        button.setArrowType(Qt.ArrowType.RightArrow)
        button.setProperty("role", "disclosure")
        parent.addWidget(button)
        content = QWidget()
        body = QVBoxLayout(content)
        body.setContentsMargins(0, 4, 0, 0)
        body.setSpacing(12)
        content.hide()
        parent.addWidget(content)

        def toggle(checked):
            content.setVisible(checked)
            button.setArrowType(Qt.ArrowType.DownArrow if checked else Qt.ArrowType.RightArrow)

        button.toggled.connect(toggle)
        return body, button

    def build_ui(self, icon):
        root = QWidget()
        root.setObjectName("root")
        self.setCentralWidget(root)
        body = QHBoxLayout(root)
        body.setContentsMargins(0, 0, 0, 0)
        body.setSpacing(0)
        sidebar = QFrame()
        sidebar.setObjectName("sidebar")
        sidebar.setFixedWidth(194)
        side = QVBoxLayout(sidebar)
        side.setContentsMargins(14, 22, 14, 16)
        side.setSpacing(8)
        brand = QHBoxLayout()
        brand.setSpacing(9)
        logo = QLabel()
        logo.setPixmap(icon.pixmap(34, 34))
        brand.addWidget(logo)
        wordmark = QVBoxLayout()
        wordmark.setSpacing(2)
        wordmark.addWidget(self.text("ASTRIQ", "brand"))
        wordmark.addWidget(self.text("MCW / LINUX VR", "brandSub"))
        brand.addLayout(wordmark)
        side.addLayout(brand)
        side.addSpacing(34)
        side.addWidget(self.text("WORKSPACE", "eyebrow"))
        side.addSpacing(3)
        self.nav_group = QButtonGroup(self)
        self.nav_group.setExclusive(True)
        self.nav_buttons = {}
        for key, label in PAGES:
            b = QPushButton(label)
            b.setCheckable(True)
            b.setProperty("role", "navigation")
            b.setIcon(QIcon(str(ASSETS / (key + ".svg"))))
            b.setIconSize(QSize(18, 18))
            b.clicked.connect(lambda _checked=False, k=key: self.navigate(k))
            self.nav_group.addButton(b)
            self.nav_buttons[key] = b
            side.addWidget(b)
        side.addStretch()
        self.divider(side)
        side.addSpacing(8)
        side.addWidget(self.text("MCW Astriq  " + VERSION, "sidebarMeta"))
        side.addWidget(self.text("Virtual Desktop compatible", "sidebarMeta"))
        utility = QHBoxLayout()
        utility.setSpacing(6)
        about = self.button("About", self.about)
        about.setProperty("role", "quiet")
        quit_button = self.button("Quit", self.quit_app)
        quit_button.setProperty("role", "quiet")
        utility.addWidget(about)
        utility.addWidget(quit_button)
        side.addLayout(utility)
        body.addWidget(sidebar)
        workspace = QVBoxLayout()
        workspace.setContentsMargins(0, 0, 0, 0)
        workspace.setSpacing(0)
        body.addLayout(workspace, 1)
        top = QFrame()
        top.setObjectName("workspaceTop")
        toprow = QHBoxLayout(top)
        toprow.setContentsMargins(28, 12, 28, 12)
        self.breadcrumb = self.text("WORKSPACE  /  OVERVIEW", "eyebrow")
        toprow.addWidget(self.breadcrumb)
        toprow.addStretch()
        self.badge = QLabel("Starting…")
        self.badge.setObjectName("badge")
        toprow.addWidget(self.badge)
        workspace.addWidget(top)
        self.stack = QStackedWidget()
        workspace.addWidget(self.stack, 1)
        self.page_areas = {}
        self.page_shells = {}
        self.facts = {}
        self.diagnostic_facts = {}
        self.build_overview()
        self.build_accounts()
        self.build_settings()
        self.build_diagnostics()
        self.navigate("overview")
        self.statusBar().showMessage("Starting…")
        self.set_controls()

    def build_overview(self):
        layout = self.page("overview", "Overview", "Your desktop and PC VR, connected to your headset.")
        link = self.panel(layout)
        link.addWidget(self.text("HEADSET CONNECTION", "eyebrow"))
        self.facts["connection"] = self.text("Starting…", "connectionTitle")
        link.addWidget(self.facts["connection"])
        self.connection_note = self.hint("Waiting for the streamer…")
        link.addWidget(self.connection_note)
        controls = QHBoxLayout()
        controls.setSpacing(8)
        self.start_button = self.button("Start streamer", self.start_backend, True)
        self.stop_button = self.button("Stop", self.stop_backend)
        self.restart_button = self.button("Restart", self.restart_backend)
        self.disconnect_button = self.button(
            "Disconnect", lambda: self.action("/api/disconnect", "Disconnecting headset…")
        )
        for button in [self.start_button, self.stop_button, self.restart_button, self.disconnect_button]:
            controls.addWidget(button)
        controls.addStretch()
        controls.addWidget(self.button("Mirror Quest…", self.mirror_quest))
        link.addSpacing(3)
        link.addLayout(controls)
        metrics = QHBoxLayout()
        metrics.setSpacing(12)
        for key, title in [("headset", "HEADSET"), ("latency", "LATENCY"), ("fps", "VR FRAME RATE")]:
            col = self.panel(metrics)
            col.addWidget(self.text(title, "eyebrow"))
            value = self.text("—", "metric")
            value.setWordWrap(True)
            value.setFont(Fonts.mono_font())
            col.addWidget(value)
            self.facts[key] = value
        layout.addLayout(metrics)
        split = QHBoxLayout()
        split.setSpacing(12)
        desktop = self.panel(split, "Desktop stream")
        self.details(desktop, "encoder", "Encoder")
        self.details(desktop, "capture", "Display")
        desktop.addStretch()
        vr = self.panel(split, "PC VR")
        self.details(vr, "vr", "Bridge")
        self.details(vr, "openXR", "Runtime")
        vr.addStretch()
        layout.addLayout(split)
        self.pair_box = QFrame()
        self.pair_box.setProperty("role", "panel")
        pair = QVBoxLayout(self.pair_box)
        pair.setContentsMargins(18, 16, 18, 16)
        pair.addWidget(self.text("Pairing requests", "panelTitle"))
        self.pair_layout = QVBoxLayout()
        pair.addLayout(self.pair_layout)
        self.pair_box.hide()
        layout.addWidget(self.pair_box)
        layout.addWidget(
            self.hint(
                "For PC VR, enable SteamVR bridge in Settings → Connection & VR, restart Astriq, then reconnect your Quest."
            )
        )
        layout.addStretch()

    def build_accounts(self):
        layout = self.page("accounts", "Headset accounts", "Choose who can connect to this computer.")
        quest = self.panel(
            layout, "Meta Quest", "Use the Meta username signed in to Virtual Desktop on your headset."
        )
        quest.addWidget(self.text("META USERNAME", "eyebrow"))
        edit = QLineEdit()
        edit.setPlaceholderText("Your Meta username")
        edit.setClearButtonEnabled(True)
        edit.setObjectName("account_meta")
        edit.setMinimumHeight(30)
        edit.setMaximumWidth(480)
        edit.textEdited.connect(lambda _text: self.mark_account("meta"))
        quest.addWidget(edit)
        self.account_edits["meta"] = edit
        quest.addWidget(
            self.hint(
                "Quest 2 and Quest 3 can use the same account. Enter your username, not your email address."
            )
        )
        steps = self.panel(layout, "Connect your headset")
        for number, title, detail in [
            ("01", "Save your username", "Use the same account as the Virtual Desktop headset app."),
            ("02", "Open Virtual Desktop", "Find this computer in your headset’s Computers list."),
            ("03", "Connect, then launch VR", "Use Launch SteamVR from the headset menu for PC VR."),
        ]:
            row = QHBoxLayout()
            row.setSpacing(14)
            count = self.text(number, "stepNumber")
            count.setFixedWidth(28)
            row.addWidget(count, 0, Qt.AlignmentFlag.AlignTop)
            text = QVBoxLayout()
            text.setSpacing(3)
            text.addWidget(self.text(title, "fieldLabel"))
            text.addWidget(self.hint(detail))
            row.addLayout(text, 1)
            steps.addLayout(row)
        other, self.other_accounts_button = self.collapsible(layout, "Other headset platforms")
        form = self.panel(other, "Additional accounts")
        for key, label in PLATFORMS:
            form.addWidget(self.text(label, "fieldLabel"))
            edit = QLineEdit()
            edit.setPlaceholderText("Username")
            edit.setClearButtonEnabled(True)
            edit.setObjectName("account_" + key)
            edit.textEdited.connect(lambda _text, k=key: self.mark_account(k))
            form.addWidget(edit)
            self.account_edits[key] = edit
        layout.addStretch()
        footer, row = self.page_footers[id(layout)]
        footer.show()
        row.addWidget(self.hint("Account changes take effect after saving."), 1)
        self.account_save = self.button("Save accounts", self.save_accounts, True)
        self.account_save.setObjectName("save_accounts")
        self.account_save.setEnabled(False)
        row.addWidget(self.account_save)

    def build_settings(self):
        layout = self.page("settings", "Settings", "Video, audio and connection preferences in one place.")
        toolbar = QFrame()
        toolbar.setObjectName("settingsToolbar")
        links = QHBoxLayout(toolbar)
        links.setContentsMargins(28, 9, 28, 9)
        links.setSpacing(8)
        self.settings_sections = {}
        for key, title in [("video", "Video"), ("audio", "Audio"), ("connection", "Connection")]:
            b = self.button(title, lambda _checked=False, k=key: self.jump_to_setting(k))
            b.setProperty("role", "sectionLink")
            links.addWidget(b)
        links.addStretch()
        self.page_shells["settings"].insertWidget(0, toolbar)
        video = self.panel(layout, "Video & display", "Control stream quality and which display is shared.")
        self.settings_sections["video"] = video.parentWidget()
        grid = QGridLayout()
        grid.setHorizontalSpacing(18)
        grid.setVerticalSpacing(16)
        grid.setColumnStretch(0, 1)
        grid.setColumnStretch(1, 1)
        video.addLayout(grid)
        self.add_control(
            grid,
            0,
            0,
            "preferredCodec",
            "Video codec",
            [("automatic", "Automatic (H.264)"), ("h264", "H.264"), ("hevc", "HEVC / H.265")],
        )
        self.encoder_combo = self.add_control(
            grid,
            0,
            1,
            "preferredEncoder",
            "Hardware encoder",
            [
                ("auto", "Automatic"),
                ("nvenc", "NVIDIA NVENC"),
                ("va", "AMD / Intel VA-API"),
                ("vaapi", "VA-API (legacy)"),
                ("x264", "x264 (CPU)"),
                ("openh264", "OpenH264 (CPU)"),
                ("x265", "x265 (CPU)"),
            ],
        )
        self.add_control(
            grid,
            1,
            0,
            "maxFramerate",
            "Frame rate limit",
            [
                (0, "Headset preference"),
                (30, "30 FPS"),
                (45, "45 FPS"),
                (60, "60 FPS"),
                (72, "72 FPS"),
                (90, "90 FPS"),
                (120, "120 FPS"),
            ],
        )
        self.add_control(grid, 1, 1, "monitorCount", "Shared displays", kind="int", minimum=1, maximum=4)
        self.add_control(
            grid,
            2,
            0,
            "captureBackend",
            "Display capture",
            [
                ("auto", "Automatic — primary display"),
                ("mutter", "GNOME — automatic display"),
                ("portal", "System screen sharing"),
                ("x11", "X11"),
            ],
            span=2,
        )
        video.addWidget(
            self.hint("GNOME shares the primary display automatically. Switch displays from your headset.")
        )
        self.encoder_note = self.hint("Checking available encoders…")
        video.addWidget(self.encoder_note)
        self.divider(video)
        self.add_switch(
            video,
            "skipUnchangedFrames",
            "Skip unchanged frames",
            "Reduce desktop encoding work when the screen is still. Applies to X11 capture.",
        )
        reset = self.button(
            "Reset screen sharing selection",
            lambda: self.action("/api/capture/reset", "Screen sharing selection reset."),
        )
        reset.setProperty("role", "quiet")
        video.addWidget(reset, 0, Qt.AlignmentFlag.AlignLeft)
        audio = self.panel(
            layout,
            "Audio & microphone",
            "Keep local listening and headset playback exactly how you want them.",
        )
        self.settings_sections["audio"] = audio.parentWidget()
        self.add_switch(
            audio, "streamAudio", "Stream PC audio", "Hear your desktop and games in the headset."
        )
        self.divider(audio)
        self.add_switch(
            audio,
            "headsetOnlyAudio",
            "Headset audio only",
            "Off: PC headphones + headset. On: mute PC output. Applies immediately.",
        )
        self.divider(audio)
        self.add_switch(
            audio,
            "autoSelectMicrophone",
            "Use the headset microphone by default",
            "Select it as the PC input while connected. Your previous input is restored on disconnect.",
        )
        connection = self.panel(layout, "Connection & VR", "Control PC VR and remote desktop access.")
        self.settings_sections["connection"] = connection.parentWidget()
        self.add_switch(
            connection,
            "steamVRBridgeEnabled",
            "SteamVR bridge",
            "Send headset tracking and VR video. Restart the streamer and SteamVR after changing this setting.",
        )
        self.divider(connection)
        self.add_switch(
            connection,
            "desktopInputEnabled",
            "Control the desktop from your headset",
            "Your physical mouse has priority. Click in the headset to take control.",
        )
        self.divider(connection)
        self.add_switch(
            connection,
            "adaptiveBitrate",
            "Adapt to network conditions",
            "Lower video bitrate when the network cannot keep up.",
        )
        self.divider(connection)
        self.add_switch(
            connection,
            "allowRemoteConnections",
            "Allow internet connections",
            "Allow connections beyond your local network.",
        )
        advanced, self.advanced_button = self.collapsible(layout, "Advanced connection options")
        block = self.panel(advanced, "Network & input")
        self.add_switch(
            block,
            "encryptLocalTraffic",
            "Encrypt local traffic",
            "Protect video and input traffic on your local network.",
        )
        self.add_switch(
            block,
            "autoAdjustBitrate",
            "Use the headset bitrate preference",
            "Let the headset request the streaming bitrate.",
        )
        self.add_switch(
            block,
            "steamVRMenuCompatibility",
            "Show Launch SteamVR",
            "Show the manual launch control in the headset menu. Applies on the next connection.",
        )
        self.add_switch(
            block, "showPairingRequests", "Show pairing requests", "Ask before a new headset connects."
        )
        self.add_switch(
            block, "lockComputer", "Lock PC on disconnect", "Lock this computer when the headset disconnects."
        )
        scroll = QGridLayout()
        block.addLayout(scroll)
        self.add_control(scroll, 0, 0, "scrollSpeed", "Scroll speed", kind="float", minimum=-10, maximum=10)
        layout.addStretch()
        footer, row = self.page_footers[id(layout)]
        footer.show()
        self.settings_note = self.hint("Your settings are up to date.")
        row.addWidget(self.settings_note, 1)
        save = self.button("Save settings", lambda: self.save_group("settings"), True)
        save.setObjectName("save_settings")
        save.setEnabled(False)
        row.addWidget(save)
        self.save_buttons["settings"] = save

    def jump_to_setting(self, key):
        self.navigate("settings")
        self.page_areas["settings"].verticalScrollBar().setValue(max(0, self.settings_sections[key].y() - 20))

    def build_diagnostics(self):
        layout = self.page("diagnostics", "Diagnostics", "Live session details and the activity log.")
        session = self.panel(layout, "Session details")
        for key, label in [("performance", "Stream statistics"), ("height", "Head tracking")]:
            self.details(session, key, label)
        for key, label in [
            ("encoder", "Video encoder"),
            ("capture", "Capture source"),
            ("openXR", "OpenXR runtime"),
        ]:
            self.details(session, key, label, self.diagnostic_facts)
        log = self.panel(layout, "Activity log")
        row = QHBoxLayout()
        row.addWidget(self.hint("Connection events and backend diagnostics."), 1)
        row.addWidget(self.button("Refresh", self.fetch_logs))
        row.addWidget(self.button("Export…", self.export_logs))
        log.addLayout(row)
        self.log_view = QPlainTextEdit()
        self.log_view.setReadOnly(True)
        self.log_view.setMinimumHeight(230)
        self.log_view.setMaximumBlockCount(1000)
        log.addWidget(self.log_view, 1)
        layout.addWidget(
            self.hint(APP_NAME + " " + VERSION + " · Native Linux streamer · Virtual Desktop compatible")
        )
        layout.addStretch()
