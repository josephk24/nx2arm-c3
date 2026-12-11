"""The library page: the ported games, in a tight left-aligned grid of covers.

The page is one dark ground: a small headline, then the grid — up to four
covers a row (fewer when the window is narrow, two on a phone-sized screen),
packed from the first column; the remainder stays on the right and the bottom,
never spread to fill the window.  Each card is a rounded cover, its name, and
its state line; the actions live on the quiet action panel at the bottom, only
while a game is picked.

Every size comes from launcher.scale, the one source: the card, the column
count and the scroll bounds are the same numbers by construction.
"""
from __future__ import annotations

from pathlib import Path

from PySide6.QtCore import QTimer, QUrl, QSize, Qt, QRectF
from PySide6.QtGui import QColor, QDesktopServices, QPainter, QPixmap
from PySide6.QtWidgets import (QFrame, QGridLayout, QHBoxLayout, QLabel, QScrollArea,
                               QSizePolicy, QVBoxLayout, QWidget)

from launcher import launch, library, packenv, runner, saves, scale, settings, steam
from launcher.ui import clear_layout, dialogs, theme
from launcher.ui.widgets import ActionPanel, CoverTile


class LibraryPage(QWidget):
    """The games in the data directory."""

    def __init__(self, app):
        super().__init__()
        self.app = app
        self.words = app.words
        self.cards: list[QWidget] = []
        self.selected_id = ''      # the picked card (kept across a refresh)
        self.rebuilding_id = ''    # the game whose runtime is rebuilding (the in-place loading)
        self.rebuild_dots = 0      # the loading animation's phase
        self.rebuild_timer = QTimer(self)   # walks the loading dots; never rebuilds the grid
        self.rebuild_timer.setInterval(400)
        self.rebuild_timer.timeout.connect(self._tick_rebuild)

        outer = QVBoxLayout(self)
        outer.setContentsMargins(0, 0, 0, 0)
        self.scroller = QScrollArea()
        self.scroller.viewport().setAutoFillBackground(True)   # the viewport
        # paints the ground itself — QSS on a QScrollArea does not reach it
        self.scroller.setWidgetResizable(True)
        self.scroller.setFrameShape(QScrollArea.NoFrame)
        outer.addWidget(self.scroller)
        self.inner = QWidget()
        self.scroller.setWidget(self.inner)
        column = QVBoxLayout(self.inner)
        column.setContentsMargins(scale.MARGIN, 18, scale.MARGIN, scale.MARGIN)
        column.setSpacing(2)

        # The headline: hidden on the empty library (the welcome badge IS the
        # page then); shown once games exist.
        user = scale.user_scale(self.app.settings.get('ui_scale'))
        self.headline = QLabel(self.words['library_headline'])
        self.headline.setObjectName('pageTitle')
        self.headline.setFont(theme.headline(user))
        self.subline = QLabel(self.words['library_subtitle'])
        self.subline.setObjectName('pageNote')
        self.subline.setFont(theme.subhead(user))
        self.subline.setWordWrap(True)
        column.addWidget(self.headline)
        column.addWidget(self.subline)
        column.addSpacing(10)

        self.grid_host = QWidget()
        self.grid_host.setSizePolicy(QSizePolicy.Expanding, QSizePolicy.Expanding)
        column.addWidget(self.grid_host, 1)   # takes the room the cards or the
        # empty state live in — a fixed-height host once clipped the empty
        # welcome to a sliver that read as "a line of grey text"
        column.addStretch(0)
        self.grid = QGridLayout(self.grid_host)
        self.grid.setContentsMargins(0, 0, 0, scale.DOCK_RESERVE)
        self.grid.setHorizontalSpacing(scale.gap(user))
        self.grid.setVerticalSpacing(scale.gap(user))
        self.grid.setAlignment(Qt.AlignTop | Qt.AlignLeft)   # packed from the first
        # column; the remainder stays on the right, never spread

        # The action panel: the chosen game's actions, at the bottom, in the
        # content's own margins, only while a game is picked.
        self.panel = ActionPanel(self.words, self)
        self.panel.run_button.clicked.connect(self._panel_run)
        self.panel.steam_button.clicked.connect(self._panel_steam)
        self.panel.desktop_button.clicked.connect(self._panel_desktop)
        self.panel.manage_button.clicked.connect(self._show_manage_dialog)

        self.refresh()

    def resizeEvent(self, event) -> None:
        super().resizeEvent(event)
        if self.cards:   # the empty state holds the whole page; only a grid of
            self.reflow(self.content_width())   # cards follows the width
        self.panel.reposition()

    def content_width(self) -> int:
        """The width the grid lays out in: between the margins, without the bar."""
        return max(0, self.scroller.viewport().width() - 2 * scale.MARGIN)

    # ---- the layout ------------------------------------------------------------------

    def rebuild(self) -> None:
        """The page is built again (the settings changed)."""
        self.words = self.app.words
        self.panel.set_words(self.words)
        self.headline.setText(self.words['library_headline'])
        self.subline.setText(self.words['library_subtitle'])
        user = scale.user_scale(self.app.settings.get('ui_scale'))
        self.headline.setFont(theme.headline(user))
        self.subline.setFont(theme.subhead(user))
        self.grid.setHorizontalSpacing(scale.gap(user))
        self.grid.setVerticalSpacing(scale.gap(user))
        self.refresh()

    def refresh(self) -> None:
        """Read the library again and show what is in it."""
        clear_layout(self.grid)
        self.cards = []
        games = library.scan(settings.library_dir())
        empty = not games
        # The page title yields to the welcome: the badge, the word and the
        # one action are the page when there is nothing to list.
        self.headline.setVisible(not empty)
        self.subline.setVisible(not empty)
        if empty:
            self.selected_id = ''
            self.panel.hide()
            self.grid.setContentsMargins(0, 0, 0, 0)   # no dock reserve: the
            # welcome centres in the whole page; the reserve exists for cards
            # that the panel could overlap — there are none here
            self.grid.addWidget(self.empty_state(), 0, 0, 1, 1)
            self.grid.setRowStretch(0, 1)
            self.grid.setColumnStretch(0, 1)
            return
        self.grid.setContentsMargins(0, 0, 0, scale.DOCK_RESERVE)
        if self.selected_id not in {game.title_id for game in games}:
            self.selected_id = ''
        for game in games:
            self.cards.append(self.card(game))
        self.reflow(self.content_width())
        self.update_panel()

    def columns(self, content_width: int) -> int:
        """How many cards fit in this content width — the one question scale answers."""
        return scale.columns(content_width, scale.user_scale(self.app.settings.get('ui_scale')),
                             self.app.small)

    def empty_state(self) -> QWidget:
        """The empty library, the desktop launcher's own welcome: a round cream
        badge with the gamepad, the welcome title, the note, and the one
        action — centred in the air, saying what to do first."""
        words = self.words
        page = QWidget()
        page.setStyleSheet('background: transparent;')
        page.setSizePolicy(QSizePolicy.Expanding, QSizePolicy.Expanding)
        column = QVBoxLayout(page)
        column.setContentsMargins(40, 40, 40, 40)
        column.setSpacing(12)
        column.addStretch(10)   # the welcome floats dead-centre in the page

        # The badge: a circle of faint cream holding the brand's gamepad.
        badge = QFrame()
        badge.setObjectName('emptyBadge')
        badge.setFixedSize(84, 84)
        badge.setStyleSheet(
            '#emptyBadge { background: rgba(255, 240, 214, 0.08);'
            ' border: 1px solid rgba(255, 240, 214, 0.22);'
            ' border-radius: 42px; }')
        badge.setAttribute(Qt.WA_StyledBackground, True)
        badge_layout = QVBoxLayout(badge)
        badge_layout.setContentsMargins(0, 0, 0, 0)
        mark = QLabel()
        mark.setAlignment(Qt.AlignCenter)
        mark.setStyleSheet('background: transparent; border: none;')
        mark.setPixmap(self.gamepad_mark(42))
        badge_layout.addWidget(mark)
        column.addWidget(badge, 0, Qt.AlignHCenter)

        # The welcome: large and centred, the note under it.
        user = scale.user_scale(self.app.settings.get('ui_scale'))
        title = QLabel(words['library_welcome'])
        title.setAlignment(Qt.AlignHCenter)
        title.setFont(theme.headline(user))
        note = QLabel(words['library_empty'])
        note.setProperty('dim', True)
        note.setAlignment(Qt.AlignHCenter)
        note.setWordWrap(True)
        note.setFont(theme.subhead(user))
        column.addWidget(title, 0, Qt.AlignHCenter)
        column.addWidget(note, 0, Qt.AlignHCenter)
        column.addSpacing(8)

        # The one action: go and build the first game.
        row = QHBoxLayout()
        row.addStretch(1)
        from launcher.ui.widgets import FlatButton
        first = FlatButton(words['library_first_build'], 'primary')
        first.clicked.connect(self._goto_build)
        row.addWidget(first)
        row.addStretch(1)
        column.addLayout(row)
        column.addStretch(10)   # mirrors the top: the block sits dead-centre
        return page

    def gamepad_mark(self, side: int) -> QPixmap:
        """The gamepad mark of the badge, drawn on the cream accent."""
        pixmap = QPixmap(side, side)
        pixmap.fill(Qt.transparent)
        painter = QPainter(pixmap)
        from launcher.ui.widgets import draw_icon
        draw_icon(painter, 'gamepad', QRectF(0, 0, side, side), QColor(theme.ACCENT))
        painter.end()
        return pixmap

    def _goto_build(self) -> None:
        """The empty library's one action: over to the Build page."""
        self.app.goto_build()

    def reflow(self, content_width: int) -> None:
        """The cards again, in the columns that fit now (the cards themselves are
        kept: only their places in the grid change)."""
        count = max(1, self.columns(content_width))
        while self.grid.count():
            self.grid.takeAt(0)
        self.grid.setRowStretch(0, 0)
        self.grid.setColumnStretch(0, 0)
        self.grid.setRowStretch(1, 0)   # no row grows: a card keeps its own height
        for index, card in enumerate(self.cards):
            self.grid.addWidget(card, index // count, index % count,
                                Qt.AlignTop | Qt.AlignHCenter)

    def card(self, game: library.Game) -> QWidget:
        """One game: its rounded cover, its name (up to two lines, the full
        name on hover), and its state line.  The panel has the actions; the
        card is the choice.  Every size is scale's, so the card, the column
        count and the scroll bounds agree by construction."""
        user = scale.user_scale(self.app.settings.get('ui_scale'))
        cover_side = round(scale.COVER * user)
        cell = scale.cell_size(user)

        box = QFrame()
        box.setObjectName('gamecard')
        theme.styled_background(box)
        box.setFocusPolicy(Qt.StrongFocus)
        box.setCursor(Qt.PointingHandCursor)
        box.setProperty('selected', game.title_id == self.selected_id)
        box.setFixedWidth(cell)
        # The card's height is its content's (cover + name + state), not whatever
        # the grid's row was stretched to: a stretched frame drew a selection box
        # far taller than the card itself (the tablet's tall rows made it plain).
        box.setSizePolicy(QSizePolicy.Fixed, QSizePolicy.Maximum)

        layout = QVBoxLayout(box)
        pad = round(scale.CARD_PAD * user)
        layout.setContentsMargins(pad, pad, pad, max(6, pad - 4))
        layout.setSpacing(5)
        layout.addWidget(self.make_cover(game, cover_side), 0, Qt.AlignHCenter)

        title = QLabel(game.name)
        title.setWordWrap(True)
        title.setAlignment(Qt.AlignHCenter)
        title.setFixedWidth(cover_side)
        title.setToolTip(game.name)   # the full name, whatever the elided line shows

        word, tone = self._state_of(game)
        dot = QLabel(f'<span style="color:{tone};">●</span>&nbsp;'
                     f'<span style="color:{theme.DIM};">{word}</span>')
        dot.setTextFormat(Qt.RichText)
        dot.setAlignment(Qt.AlignHCenter)
        layout.addWidget(title, 0, Qt.AlignTop)
        layout.addWidget(dot, 0, Qt.AlignTop)
        layout.addStretch(1)
        box._game = game   # type: ignore[attr-defined]  — the card knows its game
        box._dot = dot     # type: ignore[attr-defined]  — the loading animation touches this label
        return box

    def _state_of(self, game: library.Game) -> tuple[str, str]:
        """The state line's word and colour.  A rebuilding game is busy — amber, the
        loading dots walking; a running one says Stop; else ready or resources missing."""
        if game.title_id and game.title_id == self.rebuilding_id:
            dots = '.' * (self.rebuild_dots % 3 + 1)
            return self.words['manage_rebuild_running'] + dots, theme.BUILDING
        word = (self.words['stop'] if launch.is_running(game) else
                (self.words['ready'] if game.romfs_ready
                 else self.words['resources_missing']))
        return word, theme.READY if game.romfs_ready else theme.DANGER

    def make_cover(self, game: library.Game, side: int) -> QWidget:
        """The game's cover in a rounded rectangle — a square, the shape the
        packs' icons carry — or its first letter on the panel shade when the
        icon cannot be read."""
        radius = max(10, min(16, side // 9))
        dpr = self.devicePixelRatioF()
        image = QPixmap(str(game.icon_path)) if game.icon_path.is_file() else QPixmap()
        if not image.isNull():
            pixmap = theme.rounded(image.scaled(side, side, Qt.KeepAspectRatio,
                                                Qt.SmoothTransformation), radius)
        else:
            pixmap = theme.cover_placeholder(QSize(side, side), dpr,
                                             (game.name[:1] or '?').upper(), radius)
        return CoverTile(side, pixmap)

    # ---- picking ------------------------------------------------------------------

    def selected_game(self) -> library.Game | None:
        for card in self.cards:
            game = getattr(card, '_game', None)
            if game is not None and game.title_id == self.selected_id:
                return game
        return None

    def pick(self, card: QWidget) -> None:
        """A click picks the card (a light fill and a cream line) and brings
        the panel up; the same card again puts the panel away."""
        game = getattr(card, '_game', None)
        if game is None:
            return
        self.selected_id = '' if self.selected_id == game.title_id else game.title_id
        for other in self.cards:
            other_game = getattr(other, '_game', None)
            other.setProperty('selected', other_game is not None
                              and other_game.title_id == self.selected_id)
            theme.repolish(other)
        self.update_panel()

    def update_panel(self) -> None:
        """The panel says the chosen game, or goes away."""
        game = self.selected_game()
        if game is None:
            self.panel.hide()
            return
        running = launch.is_running(game)
        state_word, tone = self._state_of(game)
        version = f'{game.version_label}&nbsp;&nbsp;·&nbsp;&nbsp;' if game.version_label else ''
        state_html = f'{version}<span style="color:{tone};">●</span>&nbsp;{state_word}'
        self.panel.show_game(game.name,
                             self.words['stop'] if running else self.words['run'],
                             self.words['remove_steam'] if self.in_steam(game)
                             else self.words['add_steam'],
                             self.words['remove_desktop']
                             if steam.desktop_entry_path(game.title_id).is_file()
                             else self.words['add_desktop'],
                             state_html)
        # While the runtime is being rebuilt the host binary is swapped under the pack:
        # Run waits for the toast that says it ended.
        self.panel.run_button.setEnabled(game.title_id != self.rebuilding_id)

    def mousePressEvent(self, event) -> None:
        card = self.card_at(event.position().toPoint()) if event.button() == Qt.LeftButton else None
        if card is not None:
            self.pick(card)

    def mouseDoubleClickEvent(self, event) -> None:
        card = self.card_at(event.position().toPoint()) if event.button() == Qt.LeftButton else None
        if card is not None:
            self.pick(card)
            game = self.selected_game()
            if game is not None:
                self.toggle_run(game)
            return
        super().mouseDoubleClickEvent(event)

    def card_at(self, position) -> QWidget | None:
        """The card under a point, if the point fell on a card's own ground (its
        covers, its words, the gaps — not the panel, which keeps its click)."""
        target = self.childAt(position)
        while target is not None and target is not self.inner:
            if target in self.cards:
                return target
            target = target.parentWidget()
        return None

    # ---- the panel's buttons -----------------------------------------------------------

    def _panel_run(self) -> None:
        game = self.selected_game()
        if game is not None:
            self.toggle_run(game)

    def _panel_steam(self) -> None:
        game = self.selected_game()
        if game is not None:
            self.toggle_steam(game)

    def _panel_desktop(self) -> None:
        game = self.selected_game()
        if game is not None:
            self.toggle_desktop(game)

    # ---- the manage menu (the desktop launcher's own shape) ----------------------------

    def _manage_dialog(self, game: library.Game):
        """The chosen game's manage sheet: the runtime and the game again (the two ways an
        old pack follows a new engine), the folder, the run logs' export, the save's export
        and import, the language, the removal from the library (rename away, nothing
        deleted), the game data's deletion for good. (A choice sheet, not a QMenu:
        gamescope's xdg_popup kills the process.)"""
        words = self.app.words
        dialog = dialogs.ChoiceDialog(self, game.name)
        actions = {}
        if runner.porter_root() is not None:
            busy = self.build_page_busy() is not None
            actions[dialog.add_option(words['manage_rebuild_runtime'], enabled=not busy)] = \
                lambda: self.rebuild_runtime(game)
            actions[dialog.add_option(words['manage_report'], enabled=not busy)] = \
                lambda: self.rebuild_game(game)
            dialog.add_separator()
        actions[dialog.add_option(words['manage_open_folder'])] = \
            lambda: QDesktopServices.openUrl(QUrl.fromLocalFile(str(game.path)))
        actions[dialog.add_option(words['manage_export_logs'])] = \
            lambda: self._export_logs(game)
        actions[dialog.add_option(words['manage_export_save'])] = \
            lambda: self._export_save(game)
        actions[dialog.add_option(words['manage_import_save'])] = \
            lambda: self._import_save(game)
        # The game's language: the pack lists what the game supports (languages.txt), the
        # pick is written into the pack's env.txt (DM_LANG) and holds from the next run —
        # the host reads the row itself at its start. The Android app's game detail page
        # keeps the same choice in the same place. The row shows the current language and
        # opens a language sheet of its own (no popup, no inline list: another choice
        # sheet, the shape gamescope runs).
        langs = packenv.languages(game.path)
        if langs:
            current = packenv.current_language(game.path) or packenv.SYSTEM
            dialog.add_option(words['manage_language'], suffix=self._language_name(game, current),
                              on_pick=lambda row, g=game: self._pick_language_from_sheet(g, row))
        dialog.add_separator()
        actions[dialog.add_option(words['manage_remove'])] = lambda: self._remove_from_library(game)
        actions[dialog.add_option(words['manage_delete'], destructive=True)] = lambda: self._delete_game(game)
        return dialog, actions

    def _show_manage_dialog(self) -> None:
        """The chosen game's manage sheet (the desktop launcher's own shape)."""
        game = self.selected_game()
        if game is None:
            return
        dialog, actions = self._manage_dialog(game)
        picked = dialog.exec()
        if picked in actions:
            actions[picked]()

    def _pick_language(self, game: library.Game, code: str) -> None:
        """The manage menu's language pick: written into the pack's env.txt, it holds from
        the game's next run (the host reads the row itself)."""
        packenv.set_language(game.path, code)

    def _language_name(self, game: library.Game, code: str) -> str:
        """The language's shown name (the system's own word for the system pick)."""
        if code == packenv.SYSTEM:
            return self.app.words['manage_language_system']
        for c, name in packenv.languages(game.path):
            if c == code:
                return name
        return code

    def _language_sheet(self, game: library.Game) -> str | None:
        """The language picker as a choice sheet of its own (a second sheet over the
        manage one): the pack's languages, the current one checked; the picked code,
        or None when the sheet was dismissed."""
        langs = packenv.languages(game.path)
        if not langs:
            return None
        current = packenv.current_language(game.path) or packenv.SYSTEM
        dialog = dialogs.ChoiceDialog(self, self.app.words['manage_language'])
        ids = {}
        for code, name in [(packenv.SYSTEM, self.app.words['manage_language_system'])] + langs:
            ids[dialog.add_option(name, checkable=True, checked=(code == current))] = code
        return ids.get(dialog.exec())

    def _pick_language_from_sheet(self, game: library.Game, row) -> None:
        """The manage sheet's language row: open the language sheet, and when a language
        was picked write it into the pack and show it on the row (the manage sheet stays
        open, the way a select would)."""
        code = self._language_sheet(game)
        if code is None:
            return
        self._pick_language(game, code)
        row.set_suffix(self._language_name(game, code))

    def build_page_busy(self) -> str | None:
        """The message when a porter command already runs (one at a time), or None."""
        page = self.app.build_page
        if page.porter is not None and page.porter.running:
            return self.app.words['build_busy']
        return None

    def rebuild_runtime(self, game: library.Game) -> None:
        """The pack's runtime, built again without the game's files (the engine or the game's
        profile moved on). In place: the card says it is busy while the porter runs on the
        build page's machinery off-screen, and a toast carries the end — no page jump."""
        busy = self.build_page_busy()
        if busy:
            dialogs.message(self, self.app.words['app_title'], busy)
            return
        if self.app.build_page.start_rebuild_runtime(game.path, on_done=self._runtime_rebuilt):
            self.rebuilding_id = game.title_id
            self.rebuild_dots = 0
            self.refresh()
            self.rebuild_timer.start()

    def _runtime_rebuilt(self, status: str, message: str) -> None:
        """The runtime rebuild ended (the build page's callback): the card goes back to its
        state; the toast says how it went. A cancel the player did themselves stays quiet —
        the build page's own state line already says it."""
        self.rebuilding_id = ''
        self.rebuild_timer.stop()
        self.refresh()
        if status != 'cancelled':
            self.app.toast.show_message(message, 'ok' if status == 'done' else 'error')

    def _tick_rebuild(self) -> None:
        """The loading dots walk: only the busy card's own label (and the panel's state)
        is touched — never a grid rebuild."""
        self.rebuild_dots += 1
        for card in self.cards:
            game = getattr(card, '_game', None)
            dot = getattr(card, '_dot', None)
            if game is not None and dot is not None and game.title_id == self.rebuilding_id:
                word, tone = self._state_of(game)
                dot.setText(f'<span style="color:{tone};">●</span>&nbsp;'
                            f'<span style="color:{theme.DIM};">{word}</span>')
        if self.selected_id and self.selected_id == self.rebuilding_id:
            self.update_panel()

    def rebuild_game(self, game: library.Game) -> None:
        """The re-port: the remembered source file and the last port's options go back on the
        build page's form and the player is taken there — nothing starts by itself. A pack
        with no remembered source (imported), or one whose source is gone, stays here with
        a toast that says why."""
        words = self.app.words
        busy = self.build_page_busy()
        if busy:
            dialogs.message(self, words['app_title'], busy)
            return
        remembered = settings.port_source_of(game.title_id)
        if not remembered:
            self.app.toast.show_message(words['report_no_source'], 'error')
            return
        source = Path(str(remembered.get('source') or ''))
        if not source.is_file():
            self.app.toast.show_message(words['report_source_gone'].format(path=source), 'error')
            return
        page = self.app.build_page
        page.prefill_for_port(str(source), remembered)
        self.app.goto_build()
        page.inspect()   # the card reads the game; the player only presses Start

    def _remove_from_library(self, game: library.Game) -> None:
        """Rename the pack folder to a dot-name the scan passes by — nothing is
        deleted; rename it back and the game is in the library again."""
        import os
        words = self.app.words
        if not dialogs.danger_confirm(self, words['manage_remove'],
                                      words['manage_remove_confirm'].format(name=game.name),
                                      words['manage_remove_note'],
                                      words['manage_remove']):
            return
        hidden = game.path.with_name(f'.ignored-{game.path.name}')
        try:
            os.rename(game.path, hidden)
        except OSError as error:
            dialogs.message(self, words['app_title'],
                            words['manage_delete_failed'].format(error=error), 'error')
            return
        self.refresh()

    def _export_logs(self, game: library.Game) -> None:
        """The manage sheet's log export: the game's run logs bundled into one zip in a
        folder the player picks (a single file travels well — a chat, an issue)."""
        words = self.app.words
        dest = dialogs.choose_file(self, words['manage_export_logs'], words, folder=True)
        if not dest:
            return   # the player cancelled the folder picker
        try:
            bundle = launch.export_logs(game, dest)
        except OSError as error:
            dialogs.message(self, words['app_title'],
                            words['export_logs_failed'].format(error=error), 'error')
            return
        if bundle is None:
            dialogs.message(self, words['app_title'], words['export_logs_none'])
            return
        self.app.toast.show_message(words['export_logs_done'].format(path=bundle), 'ok')

    def _export_save(self, game: library.Game) -> None:
        """The manage sheet's save export: the live save (the pack's save/ and
        save_device/) as one zip in a folder the player picks — the same package the
        Android app writes, so it imports back on either side.  Refused while the game
        runs: the host commits the save periodically, and a tree copied mid-commit is
        not a save."""
        words = self.app.words
        if launch.is_running(game):
            dialogs.message(self, words['app_title'], words['save_running'])
            return
        dest = dialogs.choose_file(self, words['manage_export_save'], words, folder=True)
        if not dest:
            return   # the player cancelled the folder picker
        try:
            bundle = saves.export_save(game, dest)
        except OSError as error:
            dialogs.message(self, words['app_title'],
                            words['save_export_failed'].format(error=error), 'error')
            return
        if bundle is None:
            dialogs.message(self, words['app_title'], words['save_none'])
            return
        self.app.toast.show_message(words['save_export_done'].format(path=bundle), 'ok')

    def _import_save(self, game: library.Game) -> None:
        """The manage sheet's save import: a package (the Android app's own zip) replaces
        the live save whole.  The current save is backed up into the pack's saves/
        folder first; a package whose name carries another game's title ID is refused,
        and the swap waits for the game to stop."""
        words = self.app.words
        if launch.is_running(game):
            dialogs.message(self, words['app_title'], words['save_running'])
            return
        chosen = dialogs.choose_file(self, words['manage_import_save'], words,
                                     patterns=[(words['save_package_filter'], '*.zip')])
        if not chosen:
            return   # the player cancelled the file picker
        other = saves.title_id_in(Path(chosen).name)
        if other and other != game.title_id:
            dialogs.message(self, words['app_title'], words['save_import_other'].format(title=other))
            return
        if not dialogs.danger_confirm(self, words['manage_import_save'],
                                      words['save_import_confirm'].format(name=game.name),
                                      words['save_import_note'].format(path=game.path / saves.BACKUPS),
                                      words['manage_import_save']):
            return
        try:
            saves.import_save(game, chosen)
        except (OSError, saves.Refused) as error:
            dialogs.message(self, words['app_title'],
                            words['save_import_failed'].format(error=error), 'error')
            return
        self.app.toast.show_message(words['save_import_done'], 'ok')

    def _delete_game(self, game: library.Game) -> None:
        """Delete the pack folder itself and the game's running resources in work (the
        extraction its DM_ROMFS points at, the packed RomFS copies, the shader work),
        for good — the destructive one, and it says so twice before it acts."""
        import shutil
        words = self.app.words
        if not dialogs.danger_confirm(self, words['manage_delete'],
                                      words['manage_delete_confirm'].format(name=game.name),
                                      words['manage_delete_note'].format(path=game.path),
                                      words['manage_delete']):
            return
        try:
            shutil.rmtree(game.path)
        except OSError as error:
            dialogs.message(self, words['app_title'],
                            words['manage_delete_failed'].format(error=error), 'error')
            return
        work = library.work_dir(game.title_id)
        if work.is_dir():
            try:
                shutil.rmtree(work)
            except OSError as error:
                dialogs.message(self, words['app_title'],
                                words['manage_delete_work_failed'].format(path=work, error=error),
                                'error')
        self.refresh()

    # ---- what a player does -----------------------------------------------------------

    def toggle_run(self, game: library.Game) -> None:
        """The panel's run: Run the game, or Stop it while it is up."""
        if launch.is_running(game):
            self.stop_game(game)
            return
        self.run_game(game)

    def run_game(self, game: library.Game) -> None:
        words = self.app.words
        if game.title_id == self.rebuilding_id:
            return   # the runtime is being rebuilt (the card says so); Run is back when the toast lands
        if not game.romfs_ready:
            missing = game.romfs_path or settings.DEFAULT_WORK
            dialogs.message(self, words['app_title'],
                            words['resources_missing_msg'].format(path=missing), 'warning')
            return
        try:
            process = launch.start(game)
        except launch.AlreadyRunning as error:
            dialogs.message(self, words['app_title'], words['already_running'].format(name=game.name))
            return
        except launch.NoExecutable:
            dialogs.message(self, words['app_title'], words['no_executable'])
            return
        except OSError as error:
            dialogs.message(self, words['app_title'], words['game_failed'].format(error=error),
                            'error')
            return
        # The game runs fullscreen on top; the launcher window stays behind it (the
        # desktop's taskbar switches between them). The game runs in a session of its
        # own, so a launcher exit never kills it.
        self.watch(process, game)
        self.refresh()

    def stop_game(self, game: library.Game) -> None:
        """Stop the game (SIGTERM, then SIGKILL): the host exits gracefully and the
        game commits its saves periodically."""
        words = self.app.words
        if not dialogs.confirm(self, words['app_title'],
                               words['stop_confirm'].format(name=game.name)):
            return
        process = launch.running_process(game)
        if process is None:
            return
        process.terminate()
        if not dialogs.wait_or_kill(process, seconds=5):
            process.kill()

    def watch(self, process, game: library.Game) -> None:
        """When the game exits by itself, refresh — the panel flips back to Run."""
        timer = QTimer(self)

        def check() -> None:
            if process.poll() is None:
                return
            timer.stop()
            self.refresh()

        timer.timeout.connect(check)
        timer.start(500)

    def in_steam(self, game: library.Game) -> bool:
        return steam.find_shortcut(game.name) is not None

    def toggle_steam(self, game: library.Game) -> None:
        words = self.app.words
        if self.in_steam(game):
            try:
                removed = steam.remove_shortcut(game.name)
            except (OSError, ValueError) as error:
                dialogs.message(self, words['app_title'], words['steam_failed'].format(error=error),
                                'error')
                return
            dialogs.message(self, words['app_title'],
                            words['steam_removed'] if removed else words['steam_no_shortcuts'])
            self.refresh()
            return
        if steam.steam_root() is None:
            dialogs.message(self, words['app_title'], words['steam_missing'])
            return
        # Steam on this device is run by the desktop itself (DroidDeck keeps it
        # alive): asking the player to close it does not apply here. The shortcut
        # is written anyway — Steam reads the file when it starts (a restart of
        # the desktop, or of Steam on an ordinary machine, brings it in) — and the
        # player is told that, exactly as the desktop Steam's own behaviour is.
        steam_later = steam.steam_running()
        try:
            script = launch.write_gamescope_script(game)
            entry = steam.shortcut_entry(game.name, str(script), str(game.path),
                                         icon=str(game.icon_path) if game.icon_path.is_file() else '')
            steam.add_shortcut(entry)
        except launch.NoExecutable:
            dialogs.message(self, words['app_title'], words['no_executable'])
            return
        except (OSError, ValueError) as error:
            dialogs.message(self, words['app_title'], words['steam_failed'].format(error=error),
                            'error')
            return
        dialogs.message(self, words['app_title'],
                        words['steam_added_later'] if steam_later else words['steam_added'])
        self.refresh()

    def toggle_desktop(self, game: library.Game) -> None:
        """The desktop entry: the game shows up in the system's app menu."""
        words = self.app.words
        path = steam.desktop_entry_path(game.title_id)
        if path.is_file():
            steam.remove_desktop_entry(game.title_id)
            dialogs.message(self, words['app_title'], words['desktop_removed'])
            self.refresh()
            return
        try:
            script = launch.write_script(game)
            steam.write_desktop_entry(game.title_id, game.name, script,
                                      game.icon_path if game.icon_path.is_file() else None)
        except launch.NoExecutable:
            dialogs.message(self, words['app_title'], words['no_executable'])
            return
        except (OSError, ValueError) as error:
            dialogs.message(self, words['app_title'], words['desktop_failed'].format(error=error),
                            'error')
            return
        dialogs.message(self, words['app_title'], words['desktop_added'])
        self.refresh()
