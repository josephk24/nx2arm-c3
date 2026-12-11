"""The Build tab's first card: what the machine must provide, said once.

Offscreen Qt (the rest of the launcher's tests' platform); the rows themselves are
patched, so the assertions are about the card and never about this machine.
"""
import os
import sys
import tempfile
import unittest
from pathlib import Path
from unittest import mock

os.environ.setdefault('QT_QPA_PLATFORM', 'offscreen')

REPO = Path(__file__).resolve().parent.parent
sys.path.insert(0, str(REPO))

from PySide6.QtWidgets import QApplication, QLabel   # noqa: E402

from launcher import hostdeps, settings               # noqa: E402
from launcher.ui.app import LauncherApp               # noqa: E402
from porter import config as porter_config            # noqa: E402


class TheDepsCard(unittest.TestCase):
    """The card the Build tab opens with: missing rows, the install line, and the
    quiet one-liner when everything is there."""

    @classmethod
    def setUpClass(cls):
        cls.qt = QApplication.instance() or QApplication([])

    def setUp(self):
        self.folder = tempfile.TemporaryDirectory()
        self.addCleanup(self.folder.cleanup)
        original = settings.SETTINGS_FILE
        settings.SETTINGS_FILE = Path(self.folder.name) / 'launcher.json'
        self.addCleanup(lambda: setattr(settings, 'SETTINGS_FILE', original))
        self.nx2a_home = tempfile.TemporaryDirectory()
        self.addCleanup(self.nx2a_home.cleanup)
        original_home = os.environ.get('NX2A_HOME')
        os.environ['NX2A_HOME'] = self.nx2a_home.name
        self.addCleanup(lambda: (os.environ.pop('NX2A_HOME', None) if original_home is None
                                 else os.environ.__setitem__('NX2A_HOME', original_home)))
        original_library = os.environ.get('NX2A_LIBRARY')
        os.environ['NX2A_LIBRARY'] = str(Path(self.folder.name) / 'library')
        self.addCleanup(lambda: (os.environ.pop('NX2A_LIBRARY', None) if original_library is None
                                 else os.environ.__setitem__('NX2A_LIBRARY', original_library)))
        keys = Path(self.nx2a_home.name) / 'prod.keys'
        keys.write_text('', encoding='utf-8')
        porter_config.set_value('keys', str(keys))
        # The page's first refresh reads the real machine; keep it empty so only the test's own
        # rows are asserted on (a cleared label stays a hidden child until the event loop runs,
        # and findChildren still sees it — a machine missing Vulkan would leak its row into every test)
        with mock.patch.object(hostdeps, 'rows', return_value=[]):
            self.app = LauncherApp()
        self.addCleanup(self.app.close)
        self.page = self.app.build_page

    def card_text(self) -> str:
        return ' '.join(label.text() for label in self.page.deps_card.findChildren(QLabel))

    def test_a_missing_required_row_and_its_command_are_shown(self):
        fake = [hostdeps.Row('sdl3_headers', False, '', packages=('libsdl3-dev',)),
                hostdeps.Row('ffmpeg', False, '', required=False,
                             packages=('libavcodec-dev', 'libavutil-dev', 'libswscale-dev', 'pkg-config')),
                hostdeps.Row('vulkan', True, 'libvulkan.so.1 + renderD128')]
        with mock.patch.object(hostdeps, 'rows', return_value=fake):
            self.page.refresh_deps()
        text = self.card_text()
        self.assertIn(self.page.words['deps_sdl3_headers'], text)
        self.assertIn(self.page.words['deps_ffmpeg'], text)
        self.assertNotIn(self.page.words['deps_vulkan'], text, 'a met row is not listed')
        self.assertEqual(self.page.deps_command,
                         'sudo apt-get install -y libsdl3-dev libavcodec-dev libavutil-dev '
                         'libswscale-dev pkg-config')
        self.assertTrue(self.page.deps_copy.isEnabled())

    def test_the_copy_button_puts_the_command_on_the_clipboard(self):
        fake = [hostdeps.Row('sdl3_runtime', False, '', packages=('libsdl3-0',))]
        with mock.patch.object(hostdeps, 'rows', return_value=fake):
            self.page.refresh_deps()
            self.page.copy_deps()
        self.assertEqual(QApplication.clipboard().text(), 'sudo apt-get install -y libsdl3-0')
        self.assertEqual(self.page.deps_copy.text(), self.page.words['deps_copied'])

    def test_everything_found_is_one_quiet_line(self):
        fake = [hostdeps.Row('sdl3_headers', True, '/usr/include/SDL3'),
                hostdeps.Row('ffmpeg', True, 'pkg-config', required=False)]
        with mock.patch.object(hostdeps, 'rows', return_value=fake):
            self.page.refresh_deps()
        text = self.card_text()
        self.assertEqual(self.page.deps_head.text(), self.page.words['deps_ok'])
        self.assertNotIn('/usr/include/SDL3', text, 'a met row is not listed')
        self.assertEqual(self.page.deps_command, '')
        self.assertTrue(self.page.deps_copy.isHidden(), 'nothing to install: no button')


if __name__ == '__main__':
    unittest.main()
