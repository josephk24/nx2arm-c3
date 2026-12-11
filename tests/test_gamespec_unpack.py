"""The AI fix package importer: a pack is validated whole before anything lands.

The tool is run the way the assistant runs it on the phone (as a program, with NX2A_HOME
pointing at a temporary player folder), so the tests cover the whole path from a zip to
what ends up in the case folder.
"""
import json
import os
import subprocess
import sys
import tempfile
import unittest
import zipfile
from pathlib import Path

ROOT = Path(__file__).resolve().parents[1]
TOOL = ROOT / 'phone_tools' / 'gamespec_unpack.py'
GAME = '0100E8B028B54000'

SPEC = """# Case file

## Case index row

{"number": "case-0100E8B028B54000-black", "title": "fix(vk): black", "ids": "0100E8B028B54000"}
"""
FIX = """# based on: app 1.2.3, porter 0.4.1, fixed 2026-11-30
dm/android/front_player.c
"""


def pack(folder, name=None, members=None, spec=SPEC, fix=FIX):
    """A package as the export side writes it (spec, fix, files, orig, diff)."""
    members = members if members is not None else {
        'files/dm/android/front_player.c': 'changed',
        'orig/dm/android/front_player.c': 'original',
        'diff.patch': '--- a/dm/android/front_player.c\n',
    }
    path = folder / (name or f'{GAME}-gamespec.zip')
    with zipfile.ZipFile(path, 'w') as zf:
        if spec is not None:
            zf.writestr('spec.md', spec)
        if fix is not None:
            zf.writestr('fix.md', fix)
        for entry, body in members.items():
            zf.writestr(entry, body)
    return path


def run(source, home):
    """The tool, run as the assistant runs it."""
    environment = dict(os.environ, PYTHONUTF8='1', NX2A_HOME=str(home))
    return subprocess.run([sys.executable, str(TOOL), '--zip', str(source), '--json'],
                          capture_output=True, text=True, encoding='utf-8', env=environment)


class GamespecUnpack(unittest.TestCase):
    def setUp(self):
        self.home = Path(tempfile.mkdtemp(prefix='nx2a_import_'))

    def case(self):
        return self.home / 'gamespec' / GAME

    def test_a_clean_pack_lands_in_the_case_folder(self):
        result = run(pack(self.home), self.home)
        self.assertEqual(result.returncode, 0, result.stderr)
        out = json.loads(result.stdout)
        self.assertEqual(out['game'], GAME)
        self.assertFalse(out['conflict'])
        self.assertEqual((self.case() / 'spec.md').read_text(), SPEC)
        self.assertEqual((self.case() / 'files' / 'dm/android/front_player.c').read_text(), 'changed')
        self.assertEqual((self.case() / 'orig' / 'dm/android/front_player.c').read_text(), 'original')
        self.assertEqual(out['manifest'], ['dm/android/front_player.c'])
        self.assertIn('porter 0.4.1', out['based_on'])

    def test_a_renamed_pack_is_still_attributed_by_its_case_index(self):
        result = run(pack(self.home, name='downloaded.zip'), self.home)
        self.assertEqual(result.returncode, 0, result.stderr)
        self.assertEqual(json.loads(result.stdout)['game'], GAME)
        self.assertTrue((self.case() / 'spec.md').is_file())

    def test_an_unattributable_pack_is_refused(self):
        result = run(pack(self.home, name='mystery.zip', spec='# no ids here\n'), self.home)
        self.assertEqual(result.returncode, 2)
        self.assertIn('说不清是哪一局', result.stderr)
        self.assertFalse(self.case().exists())

    def test_a_traversing_member_is_refused_before_anything_is_written(self):
        result = run(pack(self.home, members={'../evil.txt': 'bad'}), self.home)
        self.assertEqual(result.returncode, 2)
        self.assertIn('..', result.stderr)
        self.assertFalse(self.case().exists())

    def test_an_absolute_member_is_refused(self):
        result = run(pack(self.home, members={'/etc/evil': 'bad'}), self.home)
        self.assertEqual(result.returncode, 2)
        self.assertIn('不是相对路径', result.stderr)
        self.assertFalse(self.case().exists())

    def test_game_files_and_keys_are_refused(self):
        for entry in ('files/cheat.nsp', 'files/prod.keys'):
            with self.subTest(entry=entry):
                home = Path(tempfile.mkdtemp(prefix='nx2a_import_'))
                result = run(pack(home, members={entry: 'bad'}), home)
                self.assertEqual(result.returncode, 2, result.stderr)
                self.assertNotIn('Traceback', result.stderr)
                self.assertFalse((home / 'gamespec' / GAME).exists())

    def test_an_existing_case_is_kept_and_the_pack_goes_to_staging(self):
        case = self.case()
        case.mkdir(parents=True)
        (case / 'spec.md').write_text('# local case\n')
        (case / 'events.jsonl').write_text('{"kind": "process_exit"}\n')
        result = run(pack(self.home), self.home)
        self.assertEqual(result.returncode, 0, result.stderr)
        out = json.loads(result.stdout)
        self.assertTrue(out['conflict'])
        self.assertEqual((case / 'spec.md').read_text(), '# local case\n')
        self.assertEqual((case / 'events.jsonl').read_text(), '{"kind": "process_exit"}\n')
        staged = self.home / 'import' / 'unpacked' / GAME
        self.assertEqual((staged / 'spec.md').read_text(), SPEC)


if __name__ == '__main__':
    unittest.main()
