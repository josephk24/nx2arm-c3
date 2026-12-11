"""Runtime updates rebuild the runtime with the profile the pack carries — no fingerprint check."""
import hashlib
import json
import os
from pathlib import Path
import struct
import tempfile
import unittest
from unittest.mock import patch

from porter import runtime_update


def built_component() -> bytes:
    """The bytes the fake build writes for every component."""
    header = bytearray(64); header[:6] = b'\x7fELF\x02\x01'
    struct.pack_into('<H', header, 18, 183)
    return bytes(header)


class RuntimeUpdateTest(unittest.TestCase):
    def setUp(self):
        self.temp = tempfile.TemporaryDirectory()
        self.addCleanup(self.temp.cleanup)
        self.root = Path(self.temp.name)
        self.pack = self.root / 'Game-data'
        self.pack.mkdir()
        self.title = '0100000000010000'
        self.manifest = self.pack / 'nx2a-data.json'
        self.manifest.write_text(json.dumps({'title_id': self.title, 'name': 'Game',
            'host': 'host/libdmhost.so', 'host_front': 2}))
        for name in ('mods/main', 'shaders/a', 'romfs/file', 'dlc/a',
                     'saves/slot', 'settings.txt', 'drivers/custom.so'):
            p = self.pack / name
            p.parent.mkdir(parents=True, exist_ok=True)
            p.write_bytes(b'preserve me')
        # The runtime the update replaces in place: the host in its own folder, the hooks beside the drivers.
        for name in runtime_update.RUNTIME_FILES:
            p = self.pack / name
            p.parent.mkdir(parents=True, exist_ok=True)
            p.write_bytes(b'old runtime')
        self.dm = self.root / 'tool' / 'nxnative' / 'dm'
        (self.dm / 'android').mkdir(parents=True)
        (self.dm / 'games').mkdir(parents=True)
        # the fake profile header is the profile's own game.tsv: the test computes the fingerprint the same way
        (self.dm / 'games' / 'game.py').write_text('''import pathlib, sys
out = pathlib.Path(sys.argv[3]); d = pathlib.Path(sys.argv[2])
out.write_text((d / 'game.tsv').read_text())
''')
        self.build = self.dm / 'android' / 'build.py'
        component = built_component()
        self.build.write_text(f'''import os, pathlib, sys
args = sys.argv
assert '--play' in args and '--release' in args
assert os.environ['DM_GAMES_FIRST'] == '1'
profile = pathlib.Path(os.environ['DM_GAMES_DIR']) / os.environ['DM_GAME']
assert (profile / 'game.tsv').read_text().startswith('effective game profile')
assert (profile / 'android.tsv').read_text() == 'effective android profile'
assert not list(profile.glob('*.h'))
out = pathlib.Path(args[args.index('--out')+1]); out.mkdir()
(out / 'libdmhost.so').write_bytes({component!r})
for name in ('libhook_impl.so', 'libmain_hook.so', 'libfile_redirect_hook.so', 'libgsl_alloc_hook.so'):
    (out / name).write_bytes({component!r})
''')
        self.before = {p.relative_to(self.pack).as_posix(): p.read_bytes()
                       for p in self.pack.rglob('*') if p.is_file()
                       and p.relative_to(self.pack).as_posix() not in runtime_update.RUNTIME_FILES}
        self.addCleanup(patch.stopall)
        patch.object(runtime_update, 'DM', self.dm).start()
        patch.object(runtime_update.config, 'load', return_value={}).start()
        patch.object(runtime_update.toolchain, 'find_ndk', return_value=(self.root / 'ndk', 'test')).start()
        patch.dict(os.environ, {'NX2A_WORK': str(self.root / 'work'),
                   'NX2A_HOME': str(self.root / 'home')}).start()

    def profile(self, where, text='effective game profile with adjusted memory'):
        """A profile folder (its name is the title ID) and the fingerprint its header has"""
        d = where / self.title
        d.mkdir(parents=True, exist_ok=True)
        (d / 'game.tsv').write_text(text)
        (d / 'android.tsv').write_text('effective android profile')
        return hashlib.sha256(text.encode()).hexdigest()

    def record(self, fingerprint, host='host/libdmhost.so'):
        self.manifest.write_text(json.dumps({'title_id': self.title, 'name': 'Game',
            'host': host, 'host_front': 2, 'profile_h': fingerprint}))
        self.before['nx2a-data.json'] = self.manifest.read_bytes()   # the manifest the test wrote is the baseline

    def rebuild(self):
        return runtime_update.rebuild(self.pack, jobs=1, emit=lambda _: None)

    def assert_preserved(self, manifest=True):
        for name, data in self.before.items():
            if manifest or name != 'nx2a-data.json':
                self.assertEqual((self.pack / name).read_bytes(), data, name)

    def assert_runtime_installed(self):
        """The pack's own places hold the runtime the build made."""
        self.assertEqual((self.pack / 'host/libdmhost.so').read_bytes(), built_component())
        for name in runtime_update.HOOKS:
            self.assertEqual((self.pack / 'drivers' / name).read_bytes(), built_component())

    def assert_old_runtime_in_place(self):
        """The pack still runs the runtime it ran before."""
        self.assertEqual((self.pack / 'host/libdmhost.so').read_bytes(), b'old runtime')
        for name in runtime_update.HOOKS:
            self.assertEqual((self.pack / 'drivers' / name).read_bytes(), b'old runtime')

    def test_update_without_source_keys_or_old_work(self):
        self.assertFalse((self.root / 'work').exists())
        fingerprint = self.profile(self.root / 'work' / f'{self.title}_build' / 'profile-derived')
        self.record(fingerprint)
        result = self.rebuild()
        self.assertEqual(result['data'], str(self.pack.resolve()))
        updated = json.loads(self.manifest.read_text())
        self.assertNotIn('player_api_revision', updated)   # the interface counter is gone: app updates never rebuild
        self.assertNotIn('host_front', updated)
        self.assertEqual(updated['host'], 'host/libdmhost.so')
        self.assert_runtime_installed()
        self.assertEqual(list(self.pack.glob('.runtime-*')), [])   # the staging folder is gone
        self.assert_preserved(manifest=False)

    def test_the_workspace_profile_is_the_one_that_made_the_pack(self):
        fingerprint = self.profile(self.root / 'work' / f'{self.title}_build' / 'profile-derived')
        self.record(fingerprint)
        self.rebuild()
        self.assert_preserved(manifest=False)
        # 重建成功后这份档案回写进数据包：之后的工作区删除与否都无所谓了
        embedded = self.pack / 'profile' / self.title
        self.assertEqual((embedded / 'game.tsv').read_text(), 'effective game profile with adjusted memory')
        self.assertEqual((embedded / 'android.tsv').read_text(), 'effective android profile')

    def test_the_packs_own_profile_is_used_when_the_workspace_has_none(self):
        fingerprint = self.profile(self.pack / 'profile')
        self.record(fingerprint)
        self.rebuild()
        self.assert_preserved(manifest=False)

    def test_a_changed_profile_is_rebuilt_without_asking(self):
        """No fingerprint check: a pack whose recorded profile_h matches no candidate is rebuilt
        with the profile the game has (the pack's own copy first), and the manifest names it."""
        current = self.profile(self.root / 'work' / f'{self.title}_build' / 'profile-derived')
        self.record(hashlib.sha256(b'a profile from an earlier port').hexdigest())
        result = self.rebuild()
        self.assertEqual(result['data'], str(self.pack.resolve()))
        updated = json.loads(self.manifest.read_text())
        self.assertEqual(updated['profile_h'], current)   # the manifest names the profile it was built from now
        self.assert_preserved(manifest=False)

    def test_no_profile_anywhere_is_refused(self):
        self.record(hashlib.sha256(b'effective game profile with adjusted memory').hexdigest())
        with self.assertRaisesRegex(ValueError, 'No game profile for this game'):
            self.rebuild()
        self.assert_preserved()

    def test_no_profile_anywhere_is_refused_before_compilation(self):
        self.record(hashlib.sha256(b'effective game profile with adjusted memory').hexdigest())
        with self.assertRaisesRegex(ValueError, 'No game profile for this game'):
            self.rebuild()
        self.assert_preserved()

    def test_a_pack_without_a_fingerprint_is_trusted_and_gets_one(self):
        fingerprint = self.profile(self.root / 'work' / f'{self.title}_build' / 'profile-derived')
        self.rebuild()
        updated = json.loads(self.manifest.read_text())
        self.assertEqual(updated['profile_h'], fingerprint)   # the profile the runtime was built from is recorded now
        self.assert_preserved(manifest=False)

    def test_a_pack_without_a_fingerprint_fails_when_no_profile_is_anywhere(self):
        with self.assertRaisesRegex(ValueError, 'No game profile for this game'):
            self.rebuild()
        self.assert_preserved()

    def test_failed_compilation_keeps_every_original_byte(self):
        fingerprint = self.profile(self.root / 'work' / f'{self.title}_build' / 'profile-derived')
        self.record(fingerprint)
        dead = self.pack / '.runtime-dead'
        dead.mkdir()
        (dead / 'libdmhost.so').write_bytes(b'old runtime')
        self.build.write_text('raise SystemExit(1)')
        with self.assertRaisesRegex(RuntimeError, 'Runtime compilation failed'):
            self.rebuild()
        self.assert_preserved()
        self.assert_old_runtime_in_place()
        self.assertTrue(dead.is_dir())   # the folders are taken away only after a successful commit

    def test_an_interrupted_update_leaves_the_pack_as_it_was(self):
        fingerprint = self.profile(self.root / 'work' / f'{self.title}_build' / 'profile-derived')
        self.record(fingerprint)
        with patch.object(runtime_update.os, 'replace', side_effect=KeyboardInterrupt):
            with self.assertRaises(KeyboardInterrupt):
                self.rebuild()
        self.assert_preserved()
        self.assert_old_runtime_in_place()
        self.assertEqual(list(self.pack.glob('.runtime-*')), [])

    def test_an_interrupted_update_is_taken_over_by_the_next_one(self):
        fingerprint = self.profile(self.root / 'work' / f'{self.title}_build' / 'profile-derived')
        self.record(fingerprint)
        with patch.object(runtime_update.os, 'replace', side_effect=KeyboardInterrupt):
            with self.assertRaises(KeyboardInterrupt):
                self.rebuild()
        # A hard-killed process may leave an unreferenced stage; it cannot become active by discovery.
        orphan = self.pack / '.runtime-orphan'
        orphan.mkdir()
        (orphan / 'libdmhost.so').write_bytes(b'incomplete')
        self.rebuild()
        self.assertFalse(orphan.exists())
        self.assert_runtime_installed()
        self.assert_preserved(manifest=False)

    def test_cancellation_immediately_after_commit_keeps_the_new_runtime(self):
        fingerprint = self.profile(self.root / 'work' / f'{self.title}_build' / 'profile-derived')
        self.record(fingerprint)
        replace = os.replace
        def commit_then_cancel(source, destination):
            replace(source, destination)
            if os.path.realpath(destination) == os.path.realpath(self.manifest):
                raise KeyboardInterrupt()
        with patch.object(runtime_update.os, 'replace', side_effect=commit_then_cancel):
            with self.assertRaises(KeyboardInterrupt):
                self.rebuild()
        manifest = json.loads(self.manifest.read_text())
        self.assertEqual(manifest['host'], 'host/libdmhost.so')
        self.assert_runtime_installed()
        self.assertEqual(list(self.pack.glob('.runtime-*')), [])

    def test_a_pack_from_the_old_model_is_migrated_to_the_pack_layout(self):
        # an old pack: the manifest points into a generation folder and the runtime lives there
        old = self.pack / '.runtime-old'
        old.mkdir()
        for name in runtime_update.RUNTIME_FILES:
            (old / Path(name).name).write_bytes(b'old runtime')
        fingerprint = self.profile(self.root / 'work' / f'{self.title}_build' / 'profile-derived')
        self.record(fingerprint, host='.runtime-old/libdmhost.so')
        self.rebuild()
        updated = json.loads(self.manifest.read_text())
        self.assertEqual(updated['host'], 'host/libdmhost.so')
        self.assert_runtime_installed()
        self.assertFalse(old.exists())   # the generation folder is dead now
        self.assertEqual(list(self.pack.glob('.runtime-*')), [])
        self.assert_preserved(manifest=False)

    def test_a_pack_without_a_host_gets_one(self):
        # a pack that carries no host yet: the update makes one
        (self.pack / 'host/libdmhost.so').unlink()
        (self.pack / 'host').rmdir()
        fingerprint = self.profile(self.root / 'work' / f'{self.title}_build' / 'profile-derived')
        self.record(fingerprint)
        self.rebuild()
        self.assert_runtime_installed()
        self.assert_preserved(manifest=False)

    def test_a_stale_revision_env_is_ignored(self):
        # the payload guard is gone with the interface counter: a leftover NX2A_PLAYER_API_REVISION in the
        # environment means nothing and the rebuild runs (app updates never gate a runtime rebuild on it)
        fingerprint = self.profile(self.root / 'work' / f'{self.title}_build' / 'profile-derived')
        self.record(fingerprint)
        with patch.dict(os.environ, {'NX2A_PLAYER_API_REVISION': '1'}):
            self.rebuild()
        self.assert_runtime_installed()

    def test_invalid_compiler_output_is_not_activated(self):
        fingerprint = self.profile(self.root / 'work' / f'{self.title}_build' / 'profile-derived')
        self.record(fingerprint)
        self.build.write_text(self.build.read_text() + "\n(out / 'libdmhost.so').write_bytes(b'invalid')\n")
        with self.assertRaisesRegex(ValueError, 'ARM64'):
            self.rebuild()
        self.assert_preserved()


    def test_staging_carries_the_whole_profile_into_the_build_and_back(self):
        # a profile copy that holds the per-build table: the build compiles with it, and the table
        # is written back into the pack's own copy with the rest of the staged profile
        d = self.pack / 'profile' / self.title
        d.mkdir(parents=True)
        (d / 'game.tsv').write_text('effective game profile with adjusted memory')
        (d / 'android.tsv').write_text('effective android profile')
        (d / 'ue_malloc.tsv').write_text('ue allocator rows')
        self.record(hashlib.sha256('effective game profile with adjusted memory'.encode()).hexdigest())
        self.build.write_text(self.build.read_text()
                              + "\nassert (profile / 'ue_malloc.tsv').read_text() == 'ue allocator rows'\n")
        self.rebuild()
        self.assert_runtime_installed()
        self.assertEqual((self.pack / 'profile' / self.title / 'ue_malloc.tsv').read_text(), 'ue allocator rows')
        self.assert_preserved(manifest=False)

    def test_an_old_pack_without_the_tables_gets_them_from_the_profiles_layer(self):
        # an old pack: its profile copy holds the two tsv files only. The imported profiles layer
        # holds the per-build tables, and the fill puts them into the build and back into the pack.
        fingerprint = self.profile(self.pack / 'profile')
        self.record(fingerprint)
        layer = self.root / 'home' / 'profiles' / self.title
        layer.mkdir(parents=True)
        (layer / 'ue_malloc.tsv').write_text('ue allocator rows')
        (layer / 'fps_locks.tsv').write_text('fps locks rows')
        said = []
        self.build.write_text(self.build.read_text()
                              + "\nassert (profile / 'ue_malloc.tsv').read_text() == 'ue allocator rows'\n"
                              + "assert (profile / 'fps_locks.tsv').read_text() == 'fps locks rows'\n")
        runtime_update.rebuild(self.pack, jobs=1, emit=said.append)
        self.assertTrue(any('Filled ue_malloc.tsv' in line for line in said), said)
        self.assertTrue(any('Filled fps_locks.tsv' in line for line in said), said)
        self.assertEqual((self.pack / 'profile' / self.title / 'ue_malloc.tsv').read_text(), 'ue allocator rows')
        self.assertEqual((self.pack / 'profile' / self.title / 'fps_locks.tsv').read_text(), 'fps locks rows')
        self.assert_preserved(manifest=False)

    def test_a_ue_game_missing_the_table_everywhere_is_reported_and_still_rebuilds(self):
        d = self.pack / 'profile' / self.title
        d.mkdir(parents=True)
        (d / 'game.tsv').write_text('effective game profile (Unreal Engine 5.6.1)')
        (d / 'android.tsv').write_text('effective android profile')
        self.record(hashlib.sha256(b'effective game profile (Unreal Engine 5.6.1)').hexdigest())
        said = []
        runtime_update.rebuild(self.pack, jobs=1, emit=said.append)
        self.assertTrue(any('[RED]' in line and 'ue_malloc.tsv' in line for line in said), said)
        self.assertTrue(any(line.startswith('Profile staged:') and 'game.tsv' in line for line in said), said)
        self.assert_runtime_installed()
        self.assert_preserved(manifest=False)

    def test_a_missing_table_a_game_never_had_is_only_a_note(self):
        # a game whose engine never uses ue_malloc.tsv: the absence is business as usual, a note,
        # not a [RED]
        fingerprint = self.profile(self.pack / 'profile')
        self.record(fingerprint)
        said = []
        self.rebuild_with(said)
        self.assertTrue(any(line.startswith('Profile staged:') for line in said), said)
        self.assertTrue(any('no ue_malloc.tsv' in line and not line.startswith('[RED]') for line in said), said)
        self.assertFalse(any('[RED]' in line for line in said), said)
        self.assert_runtime_installed()

    def test_the_runtimes_layout_embeds_the_staged_profile_not_the_runtime(self):
        # the app's layout: the runtime goes to the app's private runtimes folder, and the pack's
        # profile copy gets the staged profile — never the runtime binaries beside it
        runtime_dir = self.root / 'runtimes' / self.title.lower()
        fingerprint = self.profile(self.pack / 'profile')
        self.record(fingerprint)
        said = []
        with patch.dict(os.environ, {'NX2A_RUNTIMES': str(self.root / 'runtimes')}):
            runtime_update.rebuild(self.pack, jobs=1, emit=said.append)
        self.assertEqual((runtime_dir / 'libdmhost.so').read_bytes(), built_component())
        self.assertTrue((runtime_dir / 'build.json').is_file())
        embedded = self.pack / 'profile' / self.title
        self.assertEqual((embedded / 'game.tsv').read_text(), 'effective game profile with adjusted memory')
        self.assertEqual((embedded / 'android.tsv').read_text(), 'effective android profile')
        self.assertFalse((embedded / 'libdmhost.so').exists())
        self.assertFalse((embedded / 'build.json').exists())
        self.assertTrue(any(line.startswith('Profile staged:') for line in said), said)

    def rebuild_with(self, said):
        return runtime_update.rebuild(self.pack, jobs=1, emit=said.append)

    # ---- 2A.2：配置重建不污染 main 的档案来源（pack 内嵌副本被配置表覆盖前留底 profile-main/）----

    def a_config(self, text='effective game profile FROM CONFIG'):
        """一个配置文件夹：profile/<tid>/ 里是自己的档案表"""
        cfg = self.root / 'cfg'
        d = cfg / 'profile' / self.title
        d.mkdir(parents=True, exist_ok=True)
        (d / 'game.tsv').write_text(text)
        (d / 'android.tsv').write_text('effective android profile')
        return cfg

    def a_config_rebuild(self, cfg):
        return runtime_update.rebuild(self.pack, jobs=1, emit=lambda _: None,
                                      config_dir=cfg, prestaged=True)

    def test_a_config_rebuild_backs_up_the_packs_embedded_profile(self):
        self.profile(self.pack / 'profile', 'effective game profile MAIN')
        self.a_config_rebuild(self.a_config())
        # 覆盖前留底：main 的表进了 profile-main/；配置表进了内嵌副本（激活的 embed_profile）
        self.assertEqual((self.pack / 'profile-main' / self.title / 'game.tsv').read_text(),
                         'effective game profile MAIN')
        self.assertEqual((self.pack / 'profile' / self.title / 'game.tsv').read_text(),
                         'effective game profile FROM CONFIG')

    def test_a_main_rebuild_after_a_config_rebuild_uses_the_backup(self):
        self.profile(self.pack / 'profile', 'effective game profile MAIN')
        self.a_config_rebuild(self.a_config())
        self.rebuild()   # main：留底优先于被配置盖过的内嵌副本
        self.assertEqual((self.pack / 'profile' / self.title / 'game.tsv').read_text(),
                         'effective game profile MAIN')

    def test_the_backup_is_written_once(self):
        self.profile(self.pack / 'profile', 'effective game profile MAIN')
        self.a_config_rebuild(self.a_config())
        self.a_config_rebuild(self.a_config('effective game profile OTHER CONFIG'))
        # 第二次配置重建不盖留底：留的仍是最后一次 main 构建的表
        self.assertEqual((self.pack / 'profile-main' / self.title / 'game.tsv').read_text(),
                         'effective game profile MAIN')

    def test_a_pack_built_from_a_config_from_day_one_gets_no_backup(self):
        # 首次构建就是配置构建：没有 main 的表可留，不留底（main 重建退回现有候选）
        self.a_config_rebuild(self.a_config())
        self.assertFalse((self.pack / 'profile-main').exists())


if __name__ == '__main__':
    unittest.main()
