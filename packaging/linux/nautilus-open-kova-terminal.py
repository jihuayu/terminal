"""Nautilus context-menu extension: Open Kova Terminal Here (TERMINA-24)."""

import os
import subprocess
from urllib.parse import unquote, urlparse

try:
    from gi.repository import GObject, Nautilus
except ImportError:
    GObject = None
    Nautilus = None


def _uri_to_local_dir(uri: str) -> str:
    parsed = urlparse(uri)
    if parsed.scheme != "file":
        return ""
    path = unquote(parsed.path)
    if os.path.isdir(path):
        return path
    return os.path.dirname(path)


if GObject is not None and Nautilus is not None:
    class OpenKovaTerminalExtension(GObject.GObject, Nautilus.MenuProvider):
        def _launch(self, _menu, directory: str) -> None:
            subprocess.Popen(["kova-terminal", "--cwd", directory])

        def get_background_items(self, *args):
            current_folder = args[-1]
            directory = _uri_to_local_dir(current_folder.get_uri())
            if not directory:
                return []
            item = Nautilus.MenuItem(
                name="KovaTerminal::OpenHereBackground",
                label="Open Kova Terminal Here",
                tip="Open Kova Terminal in this folder",
                icon="kova-terminal",
            )
            item.connect("activate", self._launch, directory)
            return [item]

        def get_file_items(self, *args):
            files = args[-1]
            if len(files) != 1 or not files[0].is_directory():
                return []
            directory = _uri_to_local_dir(files[0].get_uri())
            if not directory:
                return []
            item = Nautilus.MenuItem(
                name="KovaTerminal::OpenHereFolder",
                label="Open Kova Terminal Here",
                tip="Open Kova Terminal in the selected folder",
                icon="kova-terminal",
            )
            item.connect("activate", self._launch, directory)
            return [item]
