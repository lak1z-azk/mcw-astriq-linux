"""MCW Dark Tech styling, aligned with the local Solviq and Orvein palettes."""

from pathlib import Path
import sys
from PySide6.QtGui import QColor, QFont, QFontDatabase, QPalette

TOKENS = {
    "bg": "#080D12",
    "nav": "#0B151E",
    "panel": "#111D27",
    "panel2": "#172631",
    "hover": "#1C303C",
    "accent": "#00BCD4",
    "accent_dim": "#0B5561",
    "active": "#21D4CC",
    "text": "#E8F1F5",
    "text2": "#91AAB8",
    "text3": "#5D7785",
    "border": "#28414C",
    "border_soft": "#1B313C",
    "warn": "#F4B253",
    "error": "#E45E65",
    "ok": "#38C89A",
}


class Fonts:
    ui = "Sans Serif"
    mono = "Monospace"

    @classmethod
    def init(cls):
        available = set(QFontDatabase.families())
        cls.ui = next(
            (f for f in ("Inter", "IBM Plex Sans", "Noto Sans", "DejaVu Sans") if f in available), cls.ui
        )
        cls.mono = next(
            (
                f
                for f in ("JetBrains Mono", "IBM Plex Mono", "Noto Sans Mono", "DejaVu Sans Mono")
                if f in available
            ),
            cls.mono,
        )

    @classmethod
    def mono_font(cls):
        font = QFont(cls.mono)
        font.setPixelSize(12)
        return font


def stylesheet():
    t = TOKENS
    assets = Path(getattr(sys, "_MEIPASS", str(Path(__file__).resolve().parent))) / "assets"
    return f'''
QMainWindow, QDialog, QWidget#root {{ background: {t["bg"]}; color: {t["text"]}; }}
QWidget {{ font-family: "{Fonts.ui}"; font-size: 13px; color: {t["text"]}; }}
QLabel {{ background: transparent; }}
QStackedWidget, QWidget#workspacePage, QWidget#pageContent {{ background: {t["bg"]}; }}
QFrame#sidebar {{ background: {t["nav"]}; border-right: 1px solid {t["border_soft"]}; }}
QFrame#settingsToolbar {{ background: {t["bg"]}; border-bottom: 1px solid {t["border_soft"]}; }}
QFrame#workspaceTop {{ background: {t["bg"]}; border-bottom: 1px solid {t["border_soft"]}; }}
QLabel[role="brand"] {{ font-size: 17px; font-weight: 700; letter-spacing: 2px; }}
QLabel[role="brandSub"] {{ font-size: 9px; color: {t["accent"]}; letter-spacing: 1px; }}
QLabel[role="eyebrow"] {{ font-size: 10px; color: {t["text3"]}; letter-spacing: 1px; font-weight: 600; }}
QLabel[role="sidebarMeta"] {{ font-size: 10px; color: {t["text3"]}; }}
QLabel[role="pageTitle"] {{ font-size: 25px; font-weight: 600; }}
QLabel[role="panelTitle"] {{ font-size: 15px; font-weight: 600; }}
QLabel[role="connectionTitle"] {{ font-size: 23px; font-weight: 600; }}
QLabel[role="fieldLabel"] {{ font-size: 13px; font-weight: 500; }}
QLabel[role="muted"] {{ color: {t["text2"]}; font-size: 12px; }}
QLabel[role="readout"] {{ font-family: "{Fonts.mono}"; font-size: 11px; }}
QLabel[role="metric"] {{ font-family: "{Fonts.mono}"; font-size: 24px; font-weight: 500; }}
QLabel[role="stepNumber"] {{ color: {t["accent"]}; font-family: "{Fonts.mono}"; font-size: 13px; }}
QFrame[role="panel"] {{ background: {t["panel"]}; border: 1px solid {t["border_soft"]}; border-radius: 7px; }}
QFrame[role="settingRow"] {{ border: none; background: transparent; }}
QFrame#separator {{ background: {t["border_soft"]}; border: none; }}
QPushButton[role="navigation"] {{ text-align: left; background: transparent; border: 1px solid transparent;
    border-radius: 5px; padding: 10px 12px; color: {t["text2"]}; font-size: 13px; }}
QPushButton[role="navigation"]:hover {{ background: {t["panel"]}; color: {t["text"]}; }}
QPushButton[role="navigation"]:focus {{ border-color: {t["border"]}; }}
QPushButton[role="navigation"]:checked {{ background: {t["panel2"]}; border-color: {t["border"]}; color: {t["active"]}; }}
QPushButton[role="quiet"] {{ background: transparent; color: {t["text2"]}; border-color: transparent; font-size: 11px; }}
QPushButton[role="quiet"]:hover {{ background: {t["panel2"]}; color: {t["text"]}; border-color: {t["border"]}; }}
QPushButton[role="sectionLink"] {{ background: {t["nav"]}; color: {t["text2"]}; padding: 6px 10px; font-size: 11px; }}
QPushButton[role="sectionLink"]:hover {{ color: {t["active"]}; border-color: {t["accent_dim"]}; }}
QToolButton[role="disclosure"] {{ border: none; background: transparent; color: {t["text2"]}; padding: 8px 0; font-size: 12px; }}
QToolButton[role="disclosure"]:hover {{ color: {t["active"]}; }}
QCheckBox[role="switch"] {{ padding: 0; margin: 0; background: transparent; border: 1px solid transparent; }}
QCheckBox[role="switch"]:focus {{ border-color: {t["accent_dim"]}; border-radius: 4px; }}
QCheckBox[role="switch"]::indicator {{ width: 36px; height: 20px; border: none; background: transparent; image: url("{assets / "switch-off.svg"}"); }}
QCheckBox[role="switch"]::indicator:checked {{ border: none; background: transparent; image: url("{assets / "switch-on.svg"}"); }}

QLabel#brand {{ font-size: 19px; font-weight: 700; letter-spacing: 2px; }}
QLabel#subtitle {{ color: {t["text2"]}; font-size: 11px; }}
QLabel#hint {{ color: {t["text2"]}; font-size: 12px; }}
QLabel#sectionTitle {{ font-size: 19px; font-weight: 600; }}
QLabel#version {{ font-family: "{Fonts.mono}"; color: {t["text3"]}; font-size: 10px; }}
QLabel#badge {{ background: {t["panel"]}; border: 1px solid {t["border"]}; border-radius: 3px;
    padding: 6px 10px; font-size: 11px; color: {t["text2"]}; }}
QLabel#badge[tone="connected"] {{ color: {t["active"]}; border-color: {t["accent_dim"]}; }}
QLabel#badge[tone="error"] {{ color: {t["warn"]}; border-color: {t["warn"]}; }}
QLabel#readout {{ font-family: "{Fonts.mono}"; font-size: 12px; }}
QFrame#top {{ background: {t["nav"]}; border-bottom: 1px solid {t["border_soft"]}; }}
QTabWidget::pane {{ border: 0; background: {t["bg"]}; }}
QTabBar {{ background: {t["nav"]}; }}
QTabBar::tab {{ background: {t["nav"]}; color: {t["text2"]}; padding: 11px 20px;
    border-bottom: 2px solid transparent; }}
QTabBar::tab:selected {{ color: {t["active"]}; background: {t["panel"]}; border-bottom-color: {t["active"]}; }}
QTabBar::tab:hover {{ color: {t["text"]}; background: {t["panel"]}; }}
QScrollArea {{ border: 0; background: {t["bg"]}; }}
QScrollArea > QWidget > QWidget {{ background: {t["bg"]}; }}
QWidget#pageFooter {{ background: {t["nav"]}; border-top: 1px solid {t["border_soft"]}; }}
QGroupBox {{ background: {t["panel"]}; border: 1px solid {t["border_soft"]}; border-radius: 3px;
    margin-top: 15px; padding: 18px 14px 14px; font-weight: 600; }}
QGroupBox::title {{ subcontrol-origin: margin; left: 12px; padding: 0 5px; color: {t["accent"]}; font-size: 11px; }}
QLineEdit, QComboBox, QSpinBox, QDoubleSpinBox {{ background: {t["bg"]}; border: 1px solid {t["border"]};
    border-radius: 3px; padding: 5px 9px; min-height: 20px; selection-background-color: {t["accent_dim"]}; }}
QLineEdit:focus, QComboBox:focus, QSpinBox:focus, QDoubleSpinBox:focus {{ border-color: {t["accent"]}; }}
QComboBox::drop-down {{ border: 0; width: 25px; }}
QComboBox::down-arrow {{ image: url("{assets / "down.svg"}"); width: 12px; height: 8px; }}
QComboBox QAbstractItemView {{ background: {t["panel"]}; color: {t["text"]}; border: 1px solid {t["border"]};
    selection-background-color: {t["hover"]}; selection-color: {t["active"]}; padding: 4px; }}
QSpinBox::up-button, QDoubleSpinBox::up-button {{ subcontrol-origin: border; subcontrol-position: top right;
    width: 23px; background: {t["panel2"]}; border-left: 1px solid {t["border"]}; border-top-right-radius: 3px; }}
QSpinBox::down-button, QDoubleSpinBox::down-button {{ subcontrol-origin: border; subcontrol-position: bottom right;
    width: 23px; background: {t["panel2"]}; border-left: 1px solid {t["border"]}; border-bottom-right-radius: 3px; }}
QSpinBox::up-arrow, QDoubleSpinBox::up-arrow {{ image: url("{assets / "up.svg"}"); width: 10px; height: 7px; }}
QSpinBox::down-arrow, QDoubleSpinBox::down-arrow {{ image: url("{assets / "down.svg"}"); width: 10px; height: 7px; }}
QPushButton {{ background: {t["panel2"]}; border: 1px solid {t["border"]}; border-radius: 3px;
    padding: 6px 13px; min-height: 20px; font-weight: 500; }}
QPushButton:hover {{ background: {t["hover"]}; border-color: {t["accent"]}; }}
QPushButton:pressed {{ background: {t["bg"]}; }}
QPushButton:focus {{ border-color: {t["accent"]}; }}
QPushButton:disabled {{ color: {t["text3"]}; background: {t["panel"]}; border-color: {t["border_soft"]}; }}
QPushButton[role="primary"] {{ background: {t["accent_dim"]}; border-color: {t["accent"]}; color: {t["text"]}; }}
QPushButton[role="primary"]:hover {{ background: {t["accent"]}; color: {t["bg"]}; }}
QPushButton[role="primary"]:disabled {{ background: {t["panel"]}; border-color: {t["border_soft"]}; color: {t["text3"]}; }}
QPushButton#danger {{ color: {t["error"]}; }}
QCheckBox {{ spacing: 10px; padding: 5px 0; font-weight: 400; }}
QCheckBox::indicator {{ width: 16px; height: 16px; border: 1px solid {t["border"]}; border-radius: 2px; background: {t["bg"]}; }}
QCheckBox::indicator:checked {{ background: {t["active"]}; border-color: {t["active"]}; image: url("{assets / "check.svg"}"); }}
QCheckBox:disabled {{ color: {t["text3"]}; }}
QPlainTextEdit {{ background: {t["panel"]}; color: {t["text2"]}; border: 1px solid {t["border_soft"]};
    border-radius: 3px; padding: 10px; font-family: "{Fonts.mono}"; font-size: 11px; }}
QStatusBar {{ background: {t["nav"]}; color: {t["text2"]}; border-top: 1px solid {t["border_soft"]}; font-size: 11px; }}
QMenu {{ background: {t["panel"]}; border: 1px solid {t["border"]}; padding: 4px; }}
QMenu::item {{ padding: 6px 18px; }}
QMenu::item:selected {{ background: {t["hover"]}; color: {t["active"]}; }}
QMenu::separator {{ height: 1px; background: {t["border_soft"]}; margin: 4px 6px; }}
QToolTip {{ background: {t["panel2"]}; color: {t["text"]}; padding: 6px; border: 1px solid {t["border"]}; }}
QScrollBar:vertical {{ background: {t["bg"]}; width: 9px; }}
QScrollBar::handle:vertical {{ background: {t["border"]}; border-radius: 3px; min-height: 30px; }}
QScrollBar:horizontal {{ background: {t["bg"]}; height: 9px; }}
QScrollBar::handle:horizontal {{ background: {t["border"]}; border-radius: 3px; min-width: 30px; }}
QScrollBar::add-line, QScrollBar::sub-line, QScrollBar::add-page, QScrollBar::sub-page {{ background: none; height: 0; width: 0; }}
'''


def apply_style(app):
    app.setStyle("Fusion")
    Fonts.init()
    palette = QPalette()
    for role, token in (
        (QPalette.ColorRole.Window, "bg"),
        (QPalette.ColorRole.WindowText, "text"),
        (QPalette.ColorRole.Base, "bg"),
        (QPalette.ColorRole.AlternateBase, "panel2"),
        (QPalette.ColorRole.Text, "text"),
        (QPalette.ColorRole.Button, "panel2"),
        (QPalette.ColorRole.ButtonText, "text"),
        (QPalette.ColorRole.Highlight, "accent_dim"),
        (QPalette.ColorRole.HighlightedText, "text"),
        (QPalette.ColorRole.ToolTipBase, "panel2"),
        (QPalette.ColorRole.ToolTipText, "text"),
    ):
        palette.setColor(role, QColor(TOKENS[token]))
    for role in (QPalette.ColorRole.WindowText, QPalette.ColorRole.Text, QPalette.ColorRole.ButtonText):
        palette.setColor(QPalette.ColorGroup.Disabled, role, QColor(TOKENS["text3"]))
    app.setPalette(palette)
    app.setStyleSheet(stylesheet())
