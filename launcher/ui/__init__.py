"""The interface's pages."""


def clear_layout(layout) -> None:
    """Empty a layout and delete the widgets it held (a page rebuilds itself when
    the settings change: the language, and with it every label, is replaced).

    The widget is hidden before it is scheduled for deletion: `deleteLater` leaves it
    a visible child until the event loop gets to it, so a card that is filled again in
    the same turn (the Build page's requirements card, re-read on demand) would show
    the old rows over the new ones for a frame."""
    while layout.count():
        item = layout.takeAt(0)
        widget = item.widget()
        if widget is not None:
            widget.hide()
            widget.deleteLater()
        elif item.layout() is not None:
            clear_layout(item.layout())
            item.layout().deleteLater()
