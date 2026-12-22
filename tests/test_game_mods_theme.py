"""porter/game_mods.py: pack_theme brings a new app's gamepad pictures to a pack ported before it, and leaves the settings alone."""
import tempfile
import unittest
from pathlib import Path

from porter import game_mods

TID = '0100CD3010AE2000'


class PackTheme(unittest.TestCase):
    def setUp(self):
        self.tmp = tempfile.TemporaryDirectory(); root = Path(self.tmp.name)
        self.pack, self.theme = root / 'pack', root / 'theme'; (self.pack / 'overlay').mkdir(parents=True); self.theme.mkdir()
        for d, body in ((self.pack / 'overlay', b'old'), (self.theme, b'new')):
            (d / 'theme.tsv').write_bytes(b'table'); (d / 'phone.png').write_bytes(body)
        (self.pack / 'settings.txt').write_bytes(b'ui=mine\n')

    def tearDown(self): self.tmp.cleanup()

    def test_new_pictures_once_and_settings_kept(self):
        self.assertIn('phone.png', game_mods.pack_theme(TID, self.pack, self.theme))
        self.assertEqual((self.pack / 'overlay/phone.png').read_bytes(), b'new')
        self.assertEqual((self.pack / 'settings.txt').read_bytes(), b'ui=mine\n')
        self.assertIsNone(game_mods.pack_theme(TID, self.pack, self.theme))

    def test_other_games_and_packs_without_a_theme_left_alone(self):
        self.assertIsNone(game_mods.pack_theme('0100000000010000', self.pack, self.theme))
        (self.pack / 'overlay/theme.tsv').unlink()
        self.assertIsNone(game_mods.pack_theme(TID, self.pack, self.theme))


if __name__ == '__main__':
    unittest.main()
