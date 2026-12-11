"""The little dialogues: something to say, a file to pick, a choice to make.

Qt's own message box and file dialog are all we need: a message with a kind
(information, a warning, an error) and a file chooser. The choice sheet is ours:
a QMenu is an xdg_popup on Wayland, and gamescope's xdg_popup support kills the
process the moment one is created — a toplevel dialog is the shape that works there.
"""
from __future__ import annotations

from pathlib import Path

from PySide6.QtCore import Qt, QRectF
from PySide6.QtGui import QColor, QFont, QPainter, QPen
from PySide6.QtWidgets import QDialog, QFileDialog, QFrame, QLabel, QMessageBox, QPushButton, QVBoxLayout, QWidget

from . import theme
from .widgets import FlatButton

KINDS = {
    'info': QMessageBox.Information,
    'warning': QMessageBox.Warning,
    'error': QMessageBox.Critical,
}


def window_of(widget):
    """The window a widget belongs to (a page widget is not a window: the dialog
    is shown against the toplevel, the way Wayland wants it)."""
    return widget.window() if widget is not None else None


class _Row(QPushButton):
    """One choice on the sheet: a quiet glass row with the words on the left and a
    cream check on the right for the current one. A destructive row speaks danger;
    a disabled row keeps its words but cannot be picked."""

    def __init__(self, text: str, *, checkable: bool = False, checked: bool = False,
                 destructive: bool = False, suffix: str = '', parent=None):
        super().__init__(text, parent)
        self.setCheckable(checkable or checked)
        self.setChecked(checked)
        self._destructive = destructive
        self._suffix = suffix
        self.setCursor(Qt.PointingHandCursor)
        self.setFocusPolicy(Qt.StrongFocus)
        self.setMinimumHeight(38)

    def set_suffix(self, suffix: str) -> None:
        """The muted mark on the row's right (the select's ▾/▴)."""
        self._suffix = suffix
        self.update()

    def paintEvent(self, event) -> None:
        painter = QPainter(self)
        painter.setRenderHint(QPainter.Antialiasing, True)
        painter.setRenderHint(QPainter.TextAntialiasing, True)
        rect = QRectF(self.rect()).adjusted(0.5, 0.5, -0.5, -0.5)
        on = self.underMouse() and self.isEnabled()
        if not self.isEnabled():
            fill, text_colour = 'rgba(255, 255, 255, 0.03)', '#5a5a62'
        elif self.isDown():
            fill, text_colour = 'rgba(255, 255, 255, 0.05)', theme.TEXT
        elif on:
            fill, text_colour = 'rgba(255, 255, 255, 0.12)', theme.TEXT
        else:
            fill, text_colour = 'rgba(255, 255, 255, 0.07)', theme.TEXT
        if self._destructive and self.isEnabled():
            text_colour = theme.DANGER
        painter.setPen(Qt.NoPen)
        painter.setBrush(FlatButton._colour(fill))
        painter.drawRoundedRect(rect, theme.R_CARD, theme.R_CARD)
        font = self.font()
        font.setWeight(QFont.DemiBold)
        painter.setFont(font)
        painter.setPen(FlatButton._colour(text_colour))
        painter.drawText(rect.adjusted(14, 0, -14, 0), Qt.AlignVCenter | Qt.AlignLeft, self.text())
        if self.isCheckable() and self.isChecked():
            painter.setPen(QPen(QColor(theme.ACCENT), 2))
            painter.drawText(rect.adjusted(0, 0, -14, 0), Qt.AlignVCenter | Qt.AlignRight, '✓')
        elif self._suffix:
            painter.setPen(FlatButton._colour(theme.MUTED))
            painter.drawText(rect.adjusted(0, 0, -14, 0), Qt.AlignVCenter | Qt.AlignRight, self._suffix)
        if self.hasFocus():
            ring = QRectF(self.rect()).adjusted(1, 1, -1, -1)
            painter.setPen(QPen(QColor(theme.FOCUS_LINE), 2))
            painter.setBrush(Qt.NoBrush)
            painter.drawRoundedRect(ring, theme.R_CARD, theme.R_CARD)


class ChoiceDialog(QDialog):
    """A modal choice sheet for the places a QMenu would die (gamescope has no working
    xdg_popup): a dim mask over the whole window and a centered glass card listing the
    choices as rows. A pick accepts with the row's id; the mask, Escape or the close
    gesture cancels (exec returns None)."""

    def __init__(self, parent=None, title: str = ''):
        super().__init__(window_of(parent), Qt.Dialog | Qt.FramelessWindowHint)
        self.setModal(True)
        self.setAttribute(Qt.WA_StyledBackground, True)
        self.setStyleSheet('QDialog { background: rgba(0, 0, 0, 0.45); }')
        self._picked: int | None = None
        self._rows: list[_Row] = []
        outer = QVBoxLayout(self)
        outer.setContentsMargins(24, 24, 24, 24)
        outer.addStretch(1)
        card = QFrame(self)
        card.setObjectName('choicesheet')
        # The heroSecondary glass, the action panel's own tokens.
        card.setStyleSheet(f'''
            QFrame#choicesheet {{
                background: rgba(26, 26, 28, 0.76);
                border: 1px solid rgba(255, 255, 255, 0.18);
                border-radius: {theme.R_SHEET}px;
            }}
        ''')
        card.setMinimumWidth(300)
        card.setMaximumWidth(400)
        self._card = card
        self._col = QVBoxLayout(card)
        self._col.setContentsMargins(14, 14, 14, 14)
        self._col.setSpacing(6)
        if title:
            head = QLabel(title)
            head.setObjectName('rowTitle')
            self._col.addWidget(head)
        outer.addWidget(card, 0, Qt.AlignCenter)
        outer.addStretch(1)

    def add_option(self, text: str, *, checkable: bool = False, checked: bool = False,
                   enabled: bool = True, destructive: bool = False, suffix: str = '',
                   on_pick=None) -> int:
        """One row on the sheet; the id the pick comes back as. A row with on_pick does
        not close the sheet: the callback runs instead (a row that opens another sheet,
        like the language picker's)."""
        row = _Row(text, checkable=checkable or checked, checked=checked,
                   destructive=destructive, suffix=suffix)
        row.setEnabled(enabled)
        row_id = len(self._rows)
        if on_pick is None:
            row.clicked.connect(lambda _checked=False, i=row_id: self._pick(i))
        else:
            row.clicked.connect(lambda _checked=False, r=row: on_pick(r))
        self._rows.append(row)
        self._col.addWidget(row)
        return row_id

    def add_separator(self) -> None:
        """The thin line between two groups of choices."""
        line = QFrame(self._card)
        line.setFixedHeight(1)
        line.setStyleSheet('background: rgba(255, 255, 255, 0.10);')
        self._col.addWidget(line)

    def add_section(self, text: str) -> None:
        """A dim word over a group of rows (the language group's own label)."""
        label = QLabel(text, self._card)
        label.setProperty('dim', True)
        self._col.addWidget(label)

    def add_widget(self, widget: QWidget) -> None:
        """An arbitrary row on the sheet (the language select's own row)."""
        self._col.addWidget(widget)

    def rows(self) -> list[_Row]:
        """The option rows, in the order they were added (the tests read them)."""
        return list(self._rows)

    def _pick(self, row_id: int) -> None:
        self._picked = row_id
        self.accept()

    def exec(self) -> int | None:
        # Cover the window the sheet belongs to; a Wayland compositor may place the
        # dialog itself, and the card stays centered either way.
        parent = self.parentWidget()
        if parent is not None:
            self.setGeometry(parent.frameGeometry())
        super().exec()
        return self._picked

    def mousePressEvent(self, event) -> None:
        if not self._card.geometry().contains(event.position().toPoint()):
            self.reject()   # the mask: a click outside the card cancels
            return
        super().mousePressEvent(event)


def message(parent, title: str, text: str, kind: str = 'info', words: dict | None = None) -> None:
    """Say something and wait for the answer."""
    box = QMessageBox(KINDS.get(kind, QMessageBox.Information), title, text,
                      QMessageBox.Ok, window_of(parent))
    box.exec()


def confirm(parent, title: str, text: str) -> bool:
    """Ask a yes/no question; True when the player accepted."""
    box = QMessageBox(QMessageBox.Question, title, text,
                      QMessageBox.Yes | QMessageBox.No, window_of(parent))
    return box.exec() == QMessageBox.Yes


def danger_confirm(parent, title: str, text: str, note: str, accept_label: str) -> bool:
    """A destructive question, the desktop launcher's shape: the words say what
    happens, the note says the price, and the destructive button never stands as
    the default."""
    box = QMessageBox(QMessageBox.Warning, title, text, QMessageBox.NoButton,
                      window_of(parent))
    box.setInformativeText(note)
    accept = box.addButton(accept_label, QMessageBox.DestructiveRole)
    cancel = box.addButton(QMessageBox.Cancel)
    box.setDefaultButton(cancel)
    box.exec()
    return box.clickedButton() is accept


def wait_or_kill(process, seconds: int = 5) -> bool:
    """Wait for a process to exit on its own; kill it when the wait runs out."""
    import time
    limit = time.monotonic() + seconds
    while time.monotonic() < limit:
        if process.poll() is not None:
            return True
        time.sleep(0.2)
    return process.poll() is not None


def choose_file(parent, title: str, words: dict, patterns: list[tuple[str, str]] | None = None,
                folder: bool = False) -> str:
    """Ask for a file (or a folder).  An empty string when the player cancels.

    The words carry the buttons' labels, but Qt's dialog speaks the system's own
    language for them; the patterns turn into the filters."""
    owner = window_of(parent)
    if folder:
        return QFileDialog.getExistingDirectory(owner, title, str(Path.home()))
    filters = ';;'.join(f'{name} ({pattern})' for name, pattern in patterns) if patterns else ''
    chosen, _filter = QFileDialog.getOpenFileName(owner, title, str(Path.home()), filters)
    return chosen
