"""The pack's config binding: the port records what it was built from (a config folder, or main),
a rebuild resolves that record (switchable, a deleted record errors instead of silently falling back),
and a config build compiles a staged copy - the tool tree is never touched."""
import json
import os
from pathlib import Path
import sys
import tempfile
import unittest
from unittest import mock

sys.path.insert(0, str(Path(__file__).resolve().parents[1]))

from porter import config_store  # noqa: E402
from porter.phone_cli import _resolve_config  # noqa: E402
from porter.runtime_update import CONFIG_APPLIED, built_from_record  # noqa: E402

TID = '0100AAAA00000000'


class ResolveTest(unittest.TestCase):
    def setUp(self):
        self.temp = tempfile.TemporaryDirectory()
        self.addCleanup(self.temp.cleanup)
        self.tmp = Path(self.temp.name)
        self.configs = self.tmp / 'configs'
        self.configs.mkdir()
        self.env = mock.patch.dict(os.environ, {'NX2A_CONFIGS': str(self.configs)}, clear=False)
        self.env.start()
        self.addCleanup(self.env.stop)
        self.folder = config_store.new_config(self.configs, TID, title='攻关', source='local',
                                              label='20261201-153000')

    def test_no_choice_uses_the_recorded_config(self):
        man = {'built_from': {'kind': 'config', 'folder': self.folder.name}}
        self.assertEqual(_resolve_config('', man), self.folder)

    def test_no_choice_and_a_main_record_is_main(self):
        self.assertIsNone(_resolve_config('', {'built_from': {'kind': 'main'}}))
        self.assertIsNone(_resolve_config('', {}))   # a pack from before configs

    def test_main_choice_wins_over_the_record(self):
        man = {'built_from': {'kind': 'config', 'folder': self.folder.name}}
        self.assertIsNone(_resolve_config('main', man))

    def test_an_explicit_folder_wins(self):
        self.assertEqual(_resolve_config(self.folder.name, {}), self.folder)

    def test_a_deleted_record_errors_instead_of_falling_back(self):
        man = {'built_from': {'kind': 'config', 'folder': f'{TID}--19990101-000000'}}
        with self.assertRaises(ValueError):
            _resolve_config('', man)

    def test_built_from_record_follows_the_env(self):
        self.assertEqual(built_from_record(), {'kind': 'main'})
        with mock.patch.dict(os.environ, {CONFIG_APPLIED: self.folder.name}, clear=False):
            rec = built_from_record()
        self.assertEqual(rec['kind'], 'config')
        self.assertEqual(rec['folder'], self.folder.name)
        self.assertEqual(rec['title'], '攻关')
        self.assertEqual(rec['digest'], config_store.config_digest(self.folder))


class DatapackRecordTest(unittest.TestCase):
    def test_the_pack_manifest_carries_built_from(self):
        from porter import datapack

        class Profile:   # the bits datapack.build reads
            id = TID
            name = 'g'
            package = 'com.example.g'
            env = []
            settings = {}
            requires = []

        tmp = tempfile.TemporaryDirectory()
        self.addCleanup(tmp.cleanup)
        dst = Path(tmp.name) / 'pack'
        record = {'kind': 'config', 'folder': f'{TID}--20261201-153000', 'title': '攻关', 'digest': 'abc'}
        datapack.build(dst, profile=Profile(), version='v1', display='g', patched=[],
                       romfs=[], shaders=[], built_from=record)
        man = json.loads((dst / 'nx2a-data.json').read_text())
        self.assertEqual(man['built_from'], record)
        # and a pack built on main carries the main record
        dst2 = Path(tmp.name) / 'pack2'
        datapack.build(dst2, profile=Profile(), version='v1', display='g', patched=[],
                       romfs=[], shaders=[], built_from={'kind': 'main'})
        self.assertEqual(json.loads((dst2 / 'nx2a-data.json').read_text())['built_from'], {'kind': 'main'})


class StagedRebuildTest(unittest.TestCase):
    """rebuild() with a config: the compile runs in a staged copy (mocked build), the tool tree is
    byte-identical afterwards, and the manifest's built_from follows the config."""

    def setUp(self):
        self.temp = tempfile.TemporaryDirectory()
        self.addCleanup(self.temp.cleanup)
        self.tmp = Path(self.temp.name)
        self.tool = self.tmp / 'tool'
        (self.tool / 'nxnative/dm/games').mkdir(parents=True)
        (self.tool / 'nxnative/dm/android').mkdir(parents=True)
        (self.tool / 'nxnative/dm/android/gfx.c').write_text('int gfx;\n')
        hooks = self.tool / 'tools/adrenotools'
        hooks.mkdir(parents=True)
        for name in ('libhook_impl.so', 'libmain_hook.so', 'libfile_redirect_hook.so', 'libgsl_alloc_hook.so'):
            (hooks / name).write_text('hook\n')
        self.configs = self.tmp / 'configs'
        self.configs.mkdir()
        self.env = mock.patch.dict(os.environ, {'NX2A_REPO': str(self.tool),
                                                'NX2A_CONFIGS': str(self.configs),
                                                'NX2A_WORK': str(self.tmp / 'work')}, clear=False)
        self.env.start()
        self.addCleanup(self.env.stop)
        self.folder = config_store.new_config(self.configs, TID, title='攻关', source='local',
                                              label='20261201-153000')
        (self.folder / 'overlay/nxnative/dm/android').mkdir(parents=True)
        (self.folder / 'overlay/nxnative/dm/android/gfx.c').write_text('int gfx; // fixed\n')
        (self.folder / 'profile' / TID).mkdir(parents=True, exist_ok=True)
        (self.folder / 'profile' / TID / 'game.tsv').write_text('name\tt\n')
        (self.folder / 'profile' / TID / 'android.tsv').write_text('x\ty\n')
        config_store.record_files(self.folder, tool=self.tool)
        self.pack = self.tmp / 'pack'
        self.pack.mkdir()
        (self.pack / 'nx2a-data.json').write_text(json.dumps({'title_id': TID, 'name': 'g'}))

    def test_the_build_runs_in_a_staged_copy(self):
        from porter import runtime_update
        seen = {}

        def fake_args(title_id, output, jobs=None, dm=None):
            seen['dm'] = dm
            return ['true']   # no compile: the fake Popen below writes the host

        class FakePopen:
            def __init__(self, args, **kw):
                out = Path(args_output[0])
                out.parent.mkdir(parents=True, exist_ok=True)
                # a minimal ARM64 ELF header, as the real build would produce
                out.write_bytes(b'\x7fELF\x02' + b'\0' * 13 + (183).to_bytes(2, 'little') + b'\0' * 100)
                self.stdout = iter([])
                self.returncode = 0

            def __enter__(self):
                return self

            def __exit__(self, *a):
                return False

            def wait(self):
                return 0

        args_output = []

        def spy_args(title_id, output, jobs=None, dm=None):
            args_output.append(str(output / 'libdmhost.so'))
            # the stage exists only while the build runs: look at it now
            seen['staged_gfx'] = (dm / 'android/gfx.c').read_text()
            seen['staged_dm'] = dm
            return fake_args(title_id, output, jobs, dm)

        before = (self.tool / 'nxnative/dm/android/gfx.c').read_bytes()
        with mock.patch.object(runtime_update, 'build_args', spy_args), \
             mock.patch.object(runtime_update.subprocess, 'Popen', FakePopen), \
             mock.patch.object(runtime_update, 'profile_fingerprint', lambda d, dm=None: 'fp'), \
             mock.patch.dict(os.environ, {CONFIG_APPLIED: self.folder.name}, clear=False):
            runtime_update.rebuild(self.pack, config_dir=self.folder, emit=lambda *a: None)
        # the compile saw the staged tree with the overlay laid over it
        self.assertNotEqual(seen['staged_dm'], runtime_update.DM)
        self.assertEqual(seen['staged_gfx'], 'int gfx; // fixed\n')
        # the tool tree is byte-identical, the staging is gone
        self.assertEqual((self.tool / 'nxnative/dm/android/gfx.c').read_bytes(), before)
        self.assertEqual([p for p in (self.tmp / 'work').rglob('nx2a-build-*')], [])
        # the manifest records the config
        man = json.loads((self.pack / 'nx2a-data.json').read_text())
        self.assertEqual(man['built_from']['kind'], 'config')
        self.assertEqual(man['built_from']['folder'], self.folder.name)


if __name__ == '__main__':
    unittest.main()
