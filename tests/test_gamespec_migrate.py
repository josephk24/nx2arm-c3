"""The migration: an old gamespec overlay (files/ + fix.md) becomes a build-config folder —
profile tables into profile/, the rest of the engine into overlay/, with base refs for the drift check."""
import json
import os
from pathlib import Path
import sys
import tempfile
import unittest
from unittest import mock

sys.path.insert(0, str(Path(__file__).resolve().parents[1] / 'phone_tools'))
sys.path.insert(0, str(Path(__file__).resolve().parents[1]))

from porter import config_store  # noqa: E402
import gamespec_migrate  # noqa: E402

TID = '0100AAAA00000000'


class MigrateTest(unittest.TestCase):
    def setUp(self):
        self.temp = tempfile.TemporaryDirectory()
        self.addCleanup(self.temp.cleanup)
        self.tmp = Path(self.temp.name)
        self.home = self.tmp / 'home'
        self.tool = self.tmp / 'tool'
        self.configs = self.tmp / 'configs'
        (self.tool / 'nxnative/dm/android').mkdir(parents=True)
        (self.tool / 'nxnative/dm/android/gfx.c').write_text('int gfx;\n')
        self.configs.mkdir()
        self.env = mock.patch.dict(os.environ, {'NX2A_REPO': str(self.tool),
                                                'NX2A_HOME': str(self.home),
                                                'NX2A_CONFIGS': str(self.configs)}, clear=False)
        self.env.start()
        self.addCleanup(self.env.stop)

    def an_overlay(self, tid=TID, files=None):
        case = self.home / 'gamespec' / tid
        files = files if files is not None else {
            f'nxnative/dm/games/{tid}/shader_map.tsv': 'map\n',
            'nxnative/dm/android/gfx.c': 'int gfx; // fixed\n',
        }
        (case / 'files').mkdir(parents=True)
        (case / 'fix.md').write_text('\n'.join(files) + '\n', encoding='utf-8')
        for rel, text in files.items():
            p = case / 'files' / rel
            p.parent.mkdir(parents=True, exist_ok=True)
            p.write_text(text, encoding='utf-8')
        return case

    def test_an_overlay_becomes_a_config_folder(self):
        case = self.an_overlay()
        out = gamespec_migrate.migrate_one(TID)
        self.assertEqual(out['result'], 'migrated')
        self.assertEqual((out['profile'], out['overlay']), (1, 1))
        folder = self.configs / out['config']
        # the profile table went to profile/, the shared file to overlay/ as a full copy
        self.assertEqual((folder / 'profile' / TID / 'shader_map.tsv').read_text(), 'map\n')
        self.assertEqual((folder / 'overlay/nxnative/dm/android/gfx.c').read_text(), 'int gfx; // fixed\n')
        man = config_store.read_manifest(folder)
        self.assertEqual(man['source'], 'migrate')
        self.assertTrue(man['title'].startswith('迁移'))
        # the base ref is the tool tree's digest of the shared file
        self.assertIn('nxnative/dm/android/gfx.c', man['base_refs'])
        self.assertEqual(config_store.drift(folder, self.tool), [])
        # the case is marked, the old overlay stays read-only where it was
        marker = json.loads((case / 'MIGRATED').read_text())
        self.assertEqual(marker['config'], out['config'])
        self.assertTrue((case / 'files/nxnative/dm/android/gfx.c').is_file())

    def test_migrating_twice_is_a_no_op(self):
        self.an_overlay()
        gamespec_migrate.migrate_one(TID)
        self.assertEqual(gamespec_migrate.migrate_one(TID)['result'], 'already')
        self.assertEqual(len(config_store.list_configs(self.configs, TID)), 1)

    def test_a_porter_patch_migrates_into_the_overlay(self):
        self.an_overlay(files={'porter/pipeline.py': '# patched\n',
                               f'nxnative/dm/games/{TID}/shader_map.tsv': 'map\n'})
        out = gamespec_migrate.migrate_one(TID)
        self.assertEqual(out['result'], 'migrated')
        folder = self.configs / out['config']
        self.assertEqual((folder / 'overlay/porter/pipeline.py').read_text(), '# patched\n')
        self.assertTrue(config_store.touches_porter(folder))

    def test_a_path_outside_the_engine_refuses_the_case(self):
        self.an_overlay(files={'tools/evil.py': 'nope\n'})
        with self.assertRaises(SystemExit):
            gamespec_migrate.migrate_one(TID)
        self.assertEqual(config_store.list_configs(self.configs, TID), [])

    def test_a_red_line_path_refuses_the_case(self):
        self.an_overlay(files={'nxnative/dm/android/prod.keys': 'nope\n'})
        with self.assertRaises(SystemExit):
            gamespec_migrate.migrate_one(TID)


class IngestTest(unittest.TestCase):
    """The repo-side ingest: a gamespec zip/folder becomes a config folder — layout detection,
    structured tid (wrapper folder or games/<tid>/ paths, never free text), non-build-input skips,
    the old profiles/ layout remap, orig baselines, and the binary-patch refusal."""

    def setUp(self):
        self.temp = tempfile.TemporaryDirectory()
        self.addCleanup(self.temp.cleanup)
        self.tmp = Path(self.temp.name)
        self.tool = self.tmp / 'tool'
        self.configs = self.tmp / 'configs'
        (self.tool / 'nxnative/dm/android').mkdir(parents=True)
        (self.tool / 'nxnative/dm/android/gfx.c').write_text('int gfx;\n')
        self.configs.mkdir()

    def a_package(self, files, *, wrapper='', orig=None, manifest=True):
        case = self.tmp / 'pkg' / wrapper if wrapper else self.tmp / 'pkg'
        (case / 'files').mkdir(parents=True, exist_ok=True)
        for rel, text in files.items():
            p = case / 'files' / rel
            p.parent.mkdir(parents=True, exist_ok=True)
            p.write_text(text, encoding='utf-8')
        if manifest:
            (case / 'fix.md').write_text('\n'.join(files) + '\n', encoding='utf-8')
        for rel, text in (orig or {}).items():
            p = case / 'orig' / rel
            p.parent.mkdir(parents=True, exist_ok=True)
            p.write_text(text, encoding='utf-8')
        return self.tmp / 'pkg'

    def test_root_layout_needs_an_explicit_tid(self):
        pkg = self.a_package({'nxnative/dm/android/gfx.c': 'int gfx; // fixed\n'})
        with self.assertRaises(SystemExit):
            gamespec_migrate.ingest(pkg, self.configs, self.tool)
        out = gamespec_migrate.ingest(pkg, self.configs, self.tool, tid=TID)
        self.assertEqual(out['result'], 'ingested')
        self.assertEqual(out['overlay'], 1)

    def test_wrapper_layout_supplies_the_tid(self):
        pkg = self.a_package({'nxnative/dm/android/gfx.c': 'int gfx; // fixed\n'}, wrapper=TID)
        out = gamespec_migrate.ingest(pkg, self.configs, self.tool)
        self.assertEqual(out['game'], TID)

    def test_games_paths_supply_the_tid(self):
        pkg = self.a_package({f'nxnative/dm/games/{TID}/android.tsv': 'row\n',
                              'nxnative/dm/android/gfx.c': 'int gfx; // fixed\n'})
        out = gamespec_migrate.ingest(pkg, self.configs, self.tool)
        self.assertEqual(out['game'], TID)
        self.assertEqual((out['profile'], out['overlay']), (1, 1))

    def test_non_build_inputs_are_skipped_not_fatal(self):
        pkg = self.a_package({'nxnative/dm/android/gfx.c': 'int gfx; // fixed\n',
                              'tests/test_x.py': 'x\n', 'env.txt': 'DM_X=1\n',
                              'nxnative/scripts/build_ipa_from_nsp.py': 's\n'}, wrapper=TID)
        out = gamespec_migrate.ingest(pkg, self.configs, self.tool)
        self.assertEqual(out['overlay'], 1)
        self.assertEqual(len(out['skipped']), 3)

    def test_a_package_of_only_non_build_inputs_is_refused(self):
        pkg = self.a_package({'nxnative/scripts/build_ipa_from_nsp.py': 's\n'}, wrapper=TID)
        with self.assertRaises(SystemExit):
            gamespec_migrate.ingest(pkg, self.configs, self.tool)

    def test_old_profiles_layout_remaps_into_the_profile(self):
        pkg = self.a_package({f'profiles/{TID}/game.tsv': 'g\n'}, wrapper=TID)
        out = gamespec_migrate.ingest(pkg, self.configs, self.tool)
        folder = self.configs / out['config']
        self.assertEqual((folder / 'profile' / TID / 'game.tsv').read_text(), 'g\n')
        self.assertEqual(out['profile'], 1)

    def test_underscore_profile_layout_remaps_too(self):
        pkg = self.a_package({f'_profile/{TID}/game.tsv': 'g\n'}, wrapper=TID)
        out = gamespec_migrate.ingest(pkg, self.configs, self.tool)
        self.assertEqual(out['profile'], 1)

    def test_nested_tests_and_deep_env_txt_are_non_build_inputs(self):
        pkg = self.a_package({'nxnative/dm/android/gfx.c': 'int gfx; // fixed\n',
                              'nxnative/dm/host/tests/test_x.py': 'x\n',
                              'nxnative/dm/gfx/tools/tests/test_y.py': 'y\n',
                              'ports/5-data/env.txt': 'DM_X=1\n'}, wrapper=TID)
        out = gamespec_migrate.ingest(pkg, self.configs, self.tool)
        self.assertEqual(out['overlay'], 1)
        self.assertEqual(len(out['skipped']), 3)

    def test_orig_becomes_the_exact_baseline(self):
        pkg = self.a_package({'nxnative/dm/android/gfx.c': 'int gfx; // fixed\n'},
                             wrapper=TID, orig={'nxnative/dm/android/gfx.c': 'int gfx; // orig\n'})
        out = gamespec_migrate.ingest(pkg, self.configs, self.tool)
        man = config_store.read_manifest(self.configs / out['config'])
        ref = man['base_refs']['nxnative/dm/android/gfx.c']
        self.assertEqual(ref['state'], 'exact')
        self.assertNotEqual(ref['digest'], config_store._sha256(self.tool / 'nxnative/dm/android/gfx.c'))
        # the tool tree differs from orig: the drift check sees it
        self.assertEqual(config_store.drift(self.configs / out['config'], self.tool),
                         ['nxnative/dm/android/gfx.c'])

    def test_missing_orig_is_an_unknown_baseline(self):
        pkg = self.a_package({'nxnative/dm/android/gfx.c': 'int gfx; // fixed\n'}, wrapper=TID)
        out = gamespec_migrate.ingest(pkg, self.configs, self.tool)
        self.assertEqual(out['unknown_bases'], ['nxnative/dm/android/gfx.c'])
        self.assertEqual(config_store.drift(self.configs / out['config'], self.tool), [])

    def test_a_binary_main_patch_is_refused(self):
        pkg = self.tmp / 'pkg'
        (pkg / 'Some Game').mkdir(parents=True)
        (pkg / 'Some Game' / 'main').write_bytes(b'\x00\x01')
        (pkg / 'Some Game' / 'backup').write_bytes(b'\x00\x02')
        with self.assertRaises(SystemExit):
            gamespec_migrate.ingest(pkg, self.configs, self.tool, tid=TID)

    def test_a_zip_ingests_like_a_folder(self):
        import zipfile
        pkg = self.a_package({'nxnative/dm/android/gfx.c': 'int gfx; // fixed\n'}, wrapper=TID)
        zpath = self.tmp / 'pkg.zip'
        with zipfile.ZipFile(zpath, 'w') as zf:
            for p in sorted(pkg.rglob('*')):
                if p.is_file():
                    zf.write(p, p.relative_to(pkg))
        out = gamespec_migrate.ingest(zpath, self.configs, self.tool)
        self.assertEqual(out['game'], TID)

    def test_a_zip_slip_is_refused(self):
        import zipfile
        zpath = self.tmp / 'evil.zip'
        with zipfile.ZipFile(zpath, 'w') as zf:
            zf.writestr('../escape.txt', 'x')
        with self.assertRaises(SystemExit):
            gamespec_migrate.ingest(zpath, self.configs, self.tool, tid=TID)


class UpdateTest(unittest.TestCase):
    """ingest --update: a second gamespec for an existing tid merges into the entry
    (one folder per tid) - touched files land and refresh their baselines, untouched
    entries stay, the overlap list is the maintainer's conflict surface."""

    def setUp(self):
        self.temp = tempfile.TemporaryDirectory()
        self.addCleanup(self.temp.cleanup)
        self.tmp = Path(self.temp.name)
        self.tool = self.tmp / 'tool'
        self.configs = self.tmp / 'configs'
        (self.tool / 'nxnative/dm/android').mkdir(parents=True)
        (self.tool / 'nxnative/dm/android/gfx.c').write_text('int gfx;\n')
        self.configs.mkdir()

    def a_package(self, name, files, *, orig=None):
        case = self.tmp / name
        (case / 'files').mkdir(parents=True, exist_ok=True)
        for rel, text in files.items():
            p = case / 'files' / rel
            p.parent.mkdir(parents=True, exist_ok=True)
            p.write_text(text, encoding='utf-8')
        for rel, text in (orig or {}).items():
            p = case / 'orig' / rel
            p.parent.mkdir(parents=True, exist_ok=True)
            p.write_text(text, encoding='utf-8')
        return case

    def test_update_merges_without_a_second_folder(self):
        base_c = 'int a;\nint gfx;\nint z;\n'
        (self.tool / 'nxnative/dm/android/gfx.c').write_text(base_c)
        first = self.a_package('p1', {f'nxnative/dm/games/{TID}/game.tsv': 'g1\n',
                                      'nxnative/dm/android/gfx.c': 'int a; // entry\nint gfx;\nint z;\n'})
        out = gamespec_migrate.ingest(first, self.configs, self.tool, tid=TID)
        folder = self.configs / out['config']
        # the second package changes a different line: the three-way merges both edits
        second = self.a_package('p2', {f'nxnative/dm/games/{TID}/android.tsv': 'a2\n',
                                       'nxnative/dm/android/gfx.c': 'int a;\nint gfx;\nint z; // newcomer\n'},
                                orig={'nxnative/dm/android/gfx.c': base_c})
        out = gamespec_migrate.ingest(second, self.configs, self.tool, tid=TID, update=True)
        self.assertEqual(out['result'], 'updated')
        self.assertEqual(len(list(self.configs.iterdir())), 1)   # no second folder
        merged = (folder / 'overlay/nxnative/dm/android/gfx.c').read_text()
        self.assertIn('// entry', merged)
        self.assertIn('// newcomer', merged)
        self.assertEqual((folder / 'profile' / TID / 'game.tsv').read_text(), 'g1\n')
        self.assertEqual((folder / 'profile' / TID / 'android.tsv').read_text(), 'a2\n')
        self.assertEqual(out['merged'], ['overlay/nxnative/dm/android/gfx.c'])
        self.assertEqual(out['conflicts'], [])
        man = config_store.read_manifest(folder)
        self.assertEqual(man['base_refs']['nxnative/dm/android/gfx.c']['state'], 'exact')
        self.assertEqual(len(man['updates']), 1)

    def test_update_a_same_line_edit_is_a_conflict_and_keeps_the_entry(self):
        first = self.a_package('p1', {'nxnative/dm/android/gfx.c': 'int gfx; // entry\n'})
        out = gamespec_migrate.ingest(first, self.configs, self.tool, tid=TID)
        folder = self.configs / out['config']
        second = self.a_package('p2', {'nxnative/dm/android/gfx.c': 'int gfx; // newcomer\n'},
                                orig={'nxnative/dm/android/gfx.c': 'int gfx;\n'})
        out = gamespec_migrate.ingest(second, self.configs, self.tool, tid=TID, update=True)
        self.assertEqual(out['conflicts'], ['overlay/nxnative/dm/android/gfx.c'])
        # the entry's version is kept for a human to merge
        self.assertEqual((folder / 'overlay/nxnative/dm/android/gfx.c').read_text(), 'int gfx; // entry\n')

    def test_update_without_an_existing_entry_fails(self):
        pkg = self.a_package('p1', {'nxnative/dm/android/gfx.c': 'int gfx; // v1\n'})
        with self.assertRaises(SystemExit):
            gamespec_migrate.ingest(pkg, self.configs, self.tool, tid=TID, update=True)


if __name__ == '__main__':
    unittest.main()
