"""The build-config store: folder layout, manifest round-trips, fingerprints, the drift check, and the
staged build tree (the tool tree is never touched)."""
import json
import os
import sys
import tempfile
import unittest
from pathlib import Path

sys.path.insert(0, str(Path(__file__).resolve().parents[1]))
from porter import config_store as cs

TID = '0100ABC000000000'


class ConfigStoreTest(unittest.TestCase):
    def setUp(self):
        self.temp = tempfile.TemporaryDirectory()
        self.addCleanup(self.temp.cleanup)
        self.tmp = Path(self.temp.name)
        self.root = self.tmp / 'configs'
        self.root.mkdir()
        # a tiny tool tree: the engine plus one prebuilt tool
        self.tool = self.tmp / 'tool'
        (self.tool / 'nxnative/dm/android').mkdir(parents=True)
        (self.tool / 'nxnative/dm/games').mkdir(parents=True)
        (self.tool / 'nxnative/dm/android/gfx.c').write_text('int gfx;\n')
        (self.tool / 'nxnative/dm/games/game.py').write_text('# machinery\n')
        (self.tool / 'tools/adrenotools').mkdir(parents=True)
        (self.tool / 'tools/adrenotools/libhook_impl.so').write_text('hook\n')

    def make_config(self, label='20261201-153000', title='攻关 2026-12-01', source='local'):
        return cs.new_config(self.root, TID, title=title, source=source, label=label)

    def test_new_config_layout_and_manifest(self):
        folder = self.make_config()
        self.assertEqual(folder.name, f'{TID}--20261201-153000')
        self.assertTrue((folder / 'profile' / TID).is_dir())
        self.assertTrue((folder / 'overlay').is_dir())
        man = cs.read_manifest(folder)
        self.assertEqual(man['schema'], cs.SCHEMA)
        self.assertEqual(man['game'], TID)
        self.assertEqual(man['title'], title := '攻关 2026-12-01')
        self.assertEqual(man['source'], 'local')
        self.assertEqual(man['files'], {})

    def test_same_second_labels_do_not_collide(self):
        a = self.make_config()
        b = cs.new_config(self.root, TID, title='x', source='local', label='20261201-153000')
        self.assertNotEqual(a, b)
        self.assertTrue(b.name.endswith('-2'))

    def test_parse_name(self):
        self.assertEqual(cs.parse_name(f'{TID}--20261201-153000'), (TID, '20261201-153000'))
        self.assertIsNone(cs.parse_name('not-a-config'))
        self.assertIsNone(cs.parse_name(f'{TID}'))
        self.assertIsNone(cs.parse_name('XYZ--label'))

    def test_record_files_and_digest(self):
        folder = self.make_config()
        (folder / 'profile' / TID / 'game.tsv').write_text('gpu_tick_rate\t19.2\n')
        (folder / 'overlay/nxnative/dm/android').mkdir(parents=True)
        (folder / 'overlay/nxnative/dm/android/gfx.c').write_text('int gfx; // fixed\n')
        man = cs.record_files(folder, tool=self.tool, base_version='0.4.1')
        self.assertEqual(set(man['files']), {f'profile/{TID}/game.tsv', 'overlay/nxnative/dm/android/gfx.c'})
        self.assertEqual(man['base_code_version'], '0.4.1')
        # the base ref is the tool tree's digest of the shared file, not the config's
        self.assertNotEqual(man['base_refs']['nxnative/dm/android/gfx.c'],
                            man['files']['overlay/nxnative/dm/android/gfx.c'])
        self.assertEqual(cs.config_digest(folder), cs.digest_of(man['files']))
        # editing a file moves the fingerprint
        before = cs.config_digest(folder)
        (folder / 'profile' / TID / 'game.tsv').write_text('gpu_tick_rate\t614.4\n')
        self.assertNotEqual(cs.config_digest(folder), before)

    def test_list_configs_newest_first(self):
        self.make_config(label='20261120-090000', title='old')
        self.make_config(label='20261201-153000', title='new')
        cs.new_config(self.root, '0100DEF000000000', title='other game', source='local', label='20261202-101010')
        found = cs.list_configs(self.root, TID)
        self.assertEqual([c['title'] for c in found], ['new', 'old'])
        other = cs.list_configs(self.root, '0100DEF000000000')
        self.assertEqual([c['title'] for c in other], ['other game'])

    def test_drift(self):
        folder = self.make_config()
        (folder / 'overlay/nxnative/dm/android').mkdir(parents=True)
        (folder / 'overlay/nxnative/dm/android/gfx.c').write_text('int gfx; // fixed\n')
        cs.record_files(folder, tool=self.tool)
        self.assertEqual(cs.drift(folder, self.tool), [])
        # an APK update changes the shared file: the config drifts
        (self.tool / 'nxnative/dm/android/gfx.c').write_text('int gfx; // upstream changed\n')
        self.assertEqual(cs.drift(folder, self.tool), ['nxnative/dm/android/gfx.c'])
        # a profile-only config never drifts
        pure = self.make_config(label='20261202-000000')
        (pure / 'profile' / TID / 'game.tsv').write_text('x\n')
        cs.record_files(pure, tool=self.tool)
        self.assertEqual(cs.drift(pure, self.tool), [])

    def test_tri_state_base_refs(self):
        folder = self.make_config()
        (folder / 'overlay/nxnative/dm/android').mkdir(parents=True)
        (folder / 'overlay/nxnative/dm/android/gfx.c').write_text('int gfx; // fixed\n')
        (folder / 'overlay/nxnative/dm/android/brand_new.c').write_text('int added;\n')
        man = cs.record_files(folder, tool=self.tool)
        # an overlay-added file (the tool tree has none) is absent, never drift while the tree lacks it
        self.assertEqual(man['base_refs']['nxnative/dm/android/brand_new.c']['state'], 'absent')
        self.assertEqual(man['base_refs']['nxnative/dm/android/gfx.c']['state'], 'exact')
        self.assertEqual(cs.drift(folder, self.tool), [])
        (self.tool / 'nxnative/dm/android/gfx.c').write_text('int gfx; // upstream changed\n')
        self.assertEqual(cs.drift(folder, self.tool), ['nxnative/dm/android/gfx.c'])
        # the tree gains a file at the added file's path: the overlay now shadows a real tree file - drift
        (self.tool / 'nxnative/dm/android/brand_new.c').write_text('int added_upstream;\n')
        self.assertEqual(sorted(cs.drift(folder, self.tool)),
                         ['nxnative/dm/android/brand_new.c', 'nxnative/dm/android/gfx.c'])
        # no tool tree at hand: unknown, informational only
        blind = self.make_config(label='20261203-000000')
        (blind / 'overlay/nxnative/dm').mkdir(parents=True)
        (blind / 'overlay/nxnative/dm/x.c').write_text('int x;\n')
        man = cs.record_files(blind)
        self.assertEqual(man['base_refs']['nxnative/dm/x.c']['state'], 'unknown')
        self.assertEqual(cs.unknown_bases(blind), ['nxnative/dm/x.c'])
        self.assertEqual(cs.drift(blind, self.tool), [])

    def test_keep_base_protects_the_orig_baseline(self):
        folder = self.make_config()
        (folder / 'overlay/nxnative/dm/android').mkdir(parents=True)
        (folder / 'overlay/nxnative/dm/android/gfx.c').write_text('int gfx; // fixed\n')
        man = cs.read_manifest(folder)
        man['base_refs']['nxnative/dm/android/gfx.c'] = {'state': 'exact', 'digest': 'orig-baseline'}
        cs.write_manifest(folder, man)
        # a refresh without keep_base recomputes from the current tree (masking the drift)...
        man = cs.record_files(folder, tool=self.tool)
        self.assertNotEqual(man['base_refs']['nxnative/dm/android/gfx.c']['digest'], 'orig-baseline')
        # ...with keep_base the ingest-written baseline survives
        man = cs.read_manifest(folder)
        man['base_refs']['nxnative/dm/android/gfx.c'] = {'state': 'exact', 'digest': 'orig-baseline'}
        cs.write_manifest(folder, man)
        man = cs.record_files(folder, tool=self.tool, keep_base=True)
        self.assertEqual(man['base_refs']['nxnative/dm/android/gfx.c']['digest'], 'orig-baseline')

    def test_v1_manifest_migrates_on_read(self):
        folder = self.make_config()
        (folder / 'overlay/nxnative/dm').mkdir(parents=True)
        (folder / 'overlay/nxnative/dm/x.c').write_text('int x;\n')
        cs.record_files(folder, tool=self.tool)
        man = cs.read_manifest(folder)
        man['schema'] = cs.SCHEMA_V1
        man['base_refs'] = {'nxnative/dm/x.c': 'a' * 64, 'nxnative/dm/gone.c': ''}
        (folder / 'manifest.json').write_text(json.dumps(man), encoding='utf-8')
        man = cs.read_manifest(folder)
        self.assertEqual(man['schema'], cs.SCHEMA)
        self.assertEqual(man['base_refs']['nxnative/dm/x.c'], {'state': 'exact', 'digest': 'a' * 64})
        self.assertEqual(man['base_refs']['nxnative/dm/gone.c'], {'state': 'absent', 'digest': ''})

    def test_stage_for_build(self):
        folder = self.make_config()
        (folder / 'overlay/nxnative/dm/android').mkdir(parents=True)
        (folder / 'overlay/nxnative/dm/android/gfx.c').write_text('int gfx; // fixed\n')
        cs.record_files(folder, tool=self.tool)
        stage = cs.stage_for_build(folder, self.tool, self.tmp)
        self.addCleanup(lambda: __import__('shutil').rmtree(stage, ignore_errors=True))
        # the overlay is laid over the copy, the rest of the engine is there, the tools are linked
        self.assertEqual((stage / 'nxnative/dm/android/gfx.c').read_text(), 'int gfx; // fixed\n')
        self.assertEqual((stage / 'nxnative/dm/games/game.py').read_text(), '# machinery\n')
        self.assertTrue((stage / 'tools/adrenotools/libhook_impl.so').is_file())
        # the tool tree is untouched
        self.assertEqual((self.tool / 'nxnative/dm/android/gfx.c').read_text(), 'int gfx;\n')

    def test_touches_porter(self):
        folder = self.make_config()
        self.assertFalse(cs.touches_porter(folder))
        (folder / 'overlay/porter').mkdir(parents=True)
        (folder / 'overlay/porter/pipeline.py').write_text('# patched\n')
        cs.record_files(folder, tool=self.tool)
        self.assertTrue(cs.touches_porter(folder))
        found = cs.list_configs(self.root, TID)
        self.assertTrue(found[0]['porter'])

    def test_stage_refuses_paths_that_would_escape_the_links(self):
        # tools/ 与 toolchain/ 在暂存树里是符号链接：overlay 写它们会穿透进真工具树——必须拒
        folder = self.make_config()
        (folder / 'overlay/tools').mkdir(parents=True)
        (folder / 'overlay/tools/evil.py').write_text('# nope\n')
        cs.record_files(folder, tool=self.tool)
        with self.assertRaises(ValueError):
            cs.stage_for_build(folder, self.tool, self.tmp)
        # 真工具树没被写
        self.assertFalse((self.tool / 'tools/evil.py').exists())

    def test_stage_carries_a_porter_patch(self):
        folder = self.make_config()
        (folder / 'overlay/porter').mkdir(parents=True)
        (folder / 'overlay/porter/pipeline.py').write_text('# patched\n')
        cs.record_files(folder, tool=self.tool)
        stage = cs.stage_for_build(folder, self.tool, self.tmp)
        self.addCleanup(lambda: __import__('shutil').rmtree(stage, ignore_errors=True))
        self.assertEqual((stage / 'porter/pipeline.py').read_text(), '# patched\n')

    def test_stage_skips_docs_and_the_other_platforms_front_ends(self):
        # docs/ 不是构建输入，dm/ios 与 dm/linux 是别的平台的前端：Android 构建永远不编译它们
        for rel in ('nxnative/docs/guide.md', 'nxnative/dm/ios/main.m', 'nxnative/dm/linux/front.c'):
            path = self.tool / rel
            path.parent.mkdir(parents=True, exist_ok=True)
            path.write_text('x\n')
        # 深层同名目录是构建输入（精确路径匹配，不按名字全树杀）
        deep = self.tool / 'nxnative/dm/games/linux'
        deep.mkdir(parents=True, exist_ok=True)
        (deep / 'data.tsv').write_text('x\n')
        folder = self.make_config()
        stage = cs.stage_for_build(folder, self.tool, self.tmp)
        self.addCleanup(lambda: __import__('shutil').rmtree(stage, ignore_errors=True))
        self.assertFalse((stage / 'nxnative/docs').exists())
        self.assertFalse((stage / 'nxnative/dm/ios').exists())
        self.assertFalse((stage / 'nxnative/dm/linux').exists())
        self.assertEqual((stage / 'nxnative/dm/games/linux/data.tsv').read_text(), 'x\n')
        self.assertEqual((stage / 'nxnative/dm/android/gfx.c').read_text(), 'int gfx;\n')

    def test_drift_deleted_flags_a_zombie_revival(self):
        folder = self.make_config()
        (folder / 'overlay/nxnative/dm/android').mkdir(parents=True)
        (folder / 'overlay/nxnative/dm/android/gfx.c').write_text('int gfx; // fixed\n')
        cs.record_files(folder, tool=self.tool)
        self.assertEqual(cs.drift_deleted(folder, self.tool), [])
        # 新代码删了被覆盖的文件：overlay 会把它复活成僵尸——删除型漂移
        (self.tool / 'nxnative/dm/android/gfx.c').unlink()
        self.assertEqual(cs.drift_deleted(folder, self.tool), ['nxnative/dm/android/gfx.c'])
        self.assertEqual(cs.drift(folder, self.tool), ['nxnative/dm/android/gfx.c'])   # 普通漂移也含它

    def test_stage_build_write_does_not_reach_the_tool_tree(self):
        folder = self.make_config()
        stage = cs.stage_for_build(folder, self.tool, self.tmp)
        self.addCleanup(lambda: __import__('shutil').rmtree(stage, ignore_errors=True))
        (stage / 'nxnative/dm/games/game.py').write_text('# build wrote here\n')
        self.assertEqual((self.tool / 'nxnative/dm/games/game.py').read_text(), '# machinery\n')


if __name__ == '__main__':
    unittest.main()
