"""The start page's settings (C3Settings.kt) carry the in-game menu's rows: the same names, tabs and order."""
import re
import unittest
from pathlib import Path

ROOT = Path(__file__).resolve().parent.parent


class C3AppMenu(unittest.TestCase):
    maxDiff = None

    def test_the_rows_are_the_in_game_menus(self):
        c = (ROOT / 'nxnative/dm/android/gfx_vk_present.c').read_text(encoding='utf-8')
        h = (ROOT / 'nxnative/dm/android/overlay_layout.h').read_text(encoding='utf-8')
        kt = (ROOT / 'android/app/src/main/java/com/nx/android/feature/c3/C3Settings.kt').read_text(encoding='utf-8')
        body = c[c.index('static const char *ovm_label('):]
        label = {}
        for k, v in re.findall(r'case (OVM_\w+): return TR\("([^"]*)"', body): label.setdefault(k, v)
        t = h[h.rindex('OVM_TAB_ITEMS[OVM_TABS][OVM_PER_TAB] = {{OVM_PAD'):]; t = re.sub(r'//.*', '', t[t.index('= {{') + 3:t.index('}};') + 2])
        game = [[re.sub(r'\s*\((beta, )?restart\)', lambda m: ' (beta)' if m[1] else '', label.get(x, x)) for x in re.findall(r'OVM_\w+', r) if x not in ('OVM_LANG', 'OVM_PAD', 'OVM_C3_SHAPE')]   # (Face buttons: with a controller only; Screen shape: in the exported game only)
                for r in re.findall(r'\{([^{}]*)\}', t)]
        game = [['Profile' if x == 'OVM_PIN' else x for x in r] for r in game]
        tabs = kt[kt.index('val tabs:'):].split('Triple("')[1:]
        app = [re.findall(r'(?:C3Row|flag|steps|bit|sens)\("([^"]*)"', x) for x in tabs]
        self.assertEqual(game, app)


if __name__ == '__main__':
    unittest.main()
