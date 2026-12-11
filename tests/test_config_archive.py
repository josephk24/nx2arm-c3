"""The config archive: export a config folder as a zip, import it as a parked sibling — never a merge,
never an overwrite, and nothing left behind on cancel or failure."""
import hashlib
import json
import os
from pathlib import Path
import sys
import tempfile
import unittest
import zipfile
from unittest import mock

sys.path.insert(0, str(Path(__file__).resolve().parents[1] / 'phone_tools'))
sys.path.insert(0, str(Path(__file__).resolve().parents[1]))

from porter import config_store  # noqa: E402
import config_pack  # noqa: E402
import config_unpack  # noqa: E402

TID = '0100AAAA00000000'


class ArchiveTest(unittest.TestCase):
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

    def a_config(self, title='攻关 2026-12-01', label='20261201-153000'):
        folder = config_store.new_config(self.configs, TID, title=title, source='local', label=label)
        (folder / 'profile' / TID / 'shader_map.tsv').write_text('map\n')
        (folder / 'overlay/nxnative/dm/android').mkdir(parents=True)
        (folder / 'overlay/nxnative/dm/android/gfx.c').write_text('int gfx; // fixed\n')
        config_store.record_files(folder, tool=self.tool)
        case = self.home / 'gamespec' / TID
        case.mkdir(parents=True, exist_ok=True)
        (case / 'spec.md').write_text('# the case\n')
        return folder

    def export(self, folder) -> Path:
        out = self.tmp / 'out.zip'
        config_pack.pack(TID, folder.name, out)
        return out

    def test_export_carries_the_whole_config(self):
        folder = self.a_config()
        out = self.export(folder)
        with zipfile.ZipFile(out) as zf:
            names = set(zf.namelist())
        self.assertEqual(names, {'manifest.json', 'spec.md',
                                 f'profile/{TID}/shader_map.tsv', 'overlay/nxnative/dm/android/gfx.c'})

    def test_export_picks_the_only_config_and_refuses_ambiguity(self):
        folder = self.a_config()
        out = self.tmp / 'auto.zip'
        config_pack.pack(TID, '', out)   # one config: no --config needed
        self.assertTrue(out.is_file())
        self.a_config(label='20261202-101010')
        with self.assertRaises(SystemExit):
            config_pack.pack(TID, '', self.tmp / 'amb.zip')

    def test_a_red_line_in_the_config_refuses_the_export(self):
        folder = self.a_config()
        (folder / 'overlay/nxnative/dm/android/prod.keys').write_text('nope\n')
        config_store.record_files(folder, tool=self.tool)
        with self.assertRaises(SystemExit):
            self.export(folder)
        self.assertFalse((self.tmp / 'out.zip').exists())

    def test_export_without_a_case_file_still_works(self):
        # 迁移/演示来的配置没有攻关文档：包照出，只是不带 spec.md
        folder = self.a_config()
        (self.home / 'gamespec' / TID / 'spec.md').unlink()
        out = self.export(folder)
        with zipfile.ZipFile(out) as zf:
            self.assertNotIn('spec.md', zf.namelist())
        other = self.tmp / 'other-configs'
        other.mkdir()
        with mock.patch.dict(os.environ, {'NX2A_CONFIGS': str(other)}, clear=False):
            result = config_unpack.unpack(out)
        self.assertEqual(result['result'], 'parked')
        self.assertEqual(result['spec'], 'none')

    def test_a_porter_patch_round_trips(self):
        # 配置带移植器补丁：导出、导入都放行（构建时跑暂存的 porter）
        folder = self.a_config()
        (folder / 'overlay/porter').mkdir(parents=True)
        (folder / 'overlay/porter/pipeline.py').write_text('# patched\n')
        config_store.record_files(folder, tool=self.tool)
        out = self.export(folder)
        other = self.tmp / 'other-configs'
        other.mkdir()
        with mock.patch.dict(os.environ, {'NX2A_CONFIGS': str(other)}, clear=False):
            result = config_unpack.unpack(out)
        self.assertEqual(result['result'], 'parked')
        landed = other / result['config']
        self.assertEqual((landed / 'overlay/porter/pipeline.py').read_text(), '# patched\n')

    def test_an_overlay_outside_the_engine_and_porter_is_refused(self):
        # tools/ 在暂存树里是符号链接：写它会穿透进真工具树——导出就拒
        folder = self.a_config()
        (folder / 'overlay/tools').mkdir(parents=True)
        (folder / 'overlay/tools/evil.py').write_text('# nope\n')
        config_store.record_files(folder, tool=self.tool)
        with self.assertRaises(SystemExit):
            self.export(folder)

    def test_import_parks_a_sibling_with_import_time_title(self):
        folder = self.a_config()
        out = self.export(folder)
        # another phone: no configs at all
        other = self.tmp / 'other-configs'
        other.mkdir()
        with mock.patch.dict(os.environ, {'NX2A_CONFIGS': str(other)}, clear=False):
            result = config_unpack.unpack(out)
        self.assertEqual(result['result'], 'parked')
        self.assertTrue(result['title'].startswith('导入 '))
        landed = other / result['config']
        man = config_store.read_manifest(landed)
        self.assertEqual(man['source'], 'import')
        self.assertEqual(man['title'], result['title'])
        self.assertEqual((landed / 'profile' / TID / 'shader_map.tsv').read_text(), 'map\n')
        self.assertEqual((landed / 'overlay/nxnative/dm/android/gfx.c').read_text(), 'int gfx; // fixed\n')
        # the spec settled into the config folder (the case dir is no longer written)
        self.assertEqual((landed / 'spec.md').read_text(), '# the case\n')

    def test_import_same_content_is_a_no_op(self):
        folder = self.a_config()
        out = self.export(folder)
        result = config_unpack.unpack(out)   # the same phone already has this config
        self.assertEqual(result['result'], 'same')
        self.assertEqual(len(config_store.list_configs(self.configs, TID)), 1)

    def test_export_refreshes_a_stale_manifest(self):
        # 改了文件没 record 就导出：打包先刷清单，包里的 manifest 与实文件一致，导入不拒
        folder = self.a_config()
        (folder / 'overlay/nxnative/dm/android/gfx.c').write_text('int gfx; // edited, not recorded\n')
        out = self.export(folder)
        other = self.tmp / 'other-configs'
        other.mkdir()
        with mock.patch.dict(os.environ, {'NX2A_CONFIGS': str(other)}, clear=False):
            result = config_unpack.unpack(out)
        self.assertEqual(result['result'], 'parked')
        landed = other / result['config']
        self.assertEqual((landed / 'overlay/nxnative/dm/android/gfx.c').read_text(),
                         'int gfx; // edited, not recorded\n')

    def test_import_noop_uses_current_content_not_the_stale_manifest(self):
        # 导出后改了本机配置（没 record，清单摘要还是旧的）：导入同一份包不能说 same——
        # 本机现内容已经和包不一样了，要并存成新配置
        folder = self.a_config()
        out = self.export(folder)
        (folder / 'overlay/nxnative/dm/android/gfx.c').write_text('int gfx; // local drift\n')
        with mock.patch.dict(os.environ, {'NX2A_CONFIGS': str(self.configs)}, clear=False):
            result = config_unpack.unpack(out)
        self.assertEqual(result['result'], 'parked')
        self.assertNotEqual(result['config'], folder.name)
        # 没动过的配置：导入同一份包才是真正的 no-op
        folder2 = self.a_config(label='20261203-000000')
        out2 = self.export(folder2)
        with mock.patch.dict(os.environ, {'NX2A_CONFIGS': str(self.configs)}, clear=False):
            result2 = config_unpack.unpack(out2)
        self.assertEqual(result2['result'], 'same')

    def test_import_refuses_a_files_key_outside_profile_and_overlay(self):
        folder = self.a_config()
        out = self.export(folder)
        # 篡改包：清单里塞一个不在 profile//overlay/ 下的键
        evil = self.tmp / 'evil.zip'
        with zipfile.ZipFile(out) as zin, zipfile.ZipFile(evil, 'w') as zout:
            for item in zin.infolist():
                data = zin.read(item.filename)
                if item.filename == 'manifest.json':
                    man = json.loads(data)
                    man['files']['etc/passwd'] = hashlib.sha256(b'x').hexdigest()
                    data = json.dumps(man).encode()
                zout.writestr(item, data)
        with self.assertRaises(SystemExit):
            config_unpack.unpack(evil)

    def test_import_refuses_a_package_over_the_size_limit(self):
        folder = self.a_config()
        out = self.export(folder)
        with mock.patch.object(config_unpack, 'MAX_PACKAGE_BYTES', 10):
            with self.assertRaises(SystemExit):
                config_unpack.unpack(out)

    def test_import_leaves_the_case_dir_alone(self):
        # 导入不再写案卷目录：spec 落在配置文件夹里，案卷的文档原样不动
        folder = self.a_config()
        out = self.export(folder)
        (self.home / 'gamespec' / TID / 'spec.md').write_text('# my own case\n')
        other = self.tmp / 'other-configs'
        other.mkdir()
        with mock.patch.dict(os.environ, {'NX2A_CONFIGS': str(other)}, clear=False):
            result = config_unpack.unpack(out)
        self.assertEqual(result['spec'], 'landed')
        self.assertEqual((other / result['config'] / 'spec.md').read_text(), '# the case\n')
        self.assertEqual((self.home / 'gamespec' / TID / 'spec.md').read_text(), '# my own case\n')

    def test_a_tampered_package_leaves_nothing(self):
        folder = self.a_config()
        out = self.export(folder)
        # tamper: change one byte of a content file inside the zip
        bad = self.tmp / 'bad.zip'
        with zipfile.ZipFile(out) as zin, zipfile.ZipFile(bad, 'w') as zout:
            for item in zin.infolist():
                data = zin.read(item.filename)
                if item.filename.endswith('gfx.c'):
                    data = data + b' '
                zout.writestr(item, data)
        before = sorted(p.name for p in self.configs.iterdir())
        with self.assertRaises(SystemExit):
            config_unpack.unpack(bad)
        self.assertEqual(sorted(p.name for p in self.configs.iterdir()), before)   # 零残留
        self.assertFalse(any(p.name.startswith('.import-') for p in self.configs.iterdir()))

    def test_an_out_of_tree_member_is_refused(self):
        folder = self.a_config()
        out = self.export(folder)
        bad = self.tmp / 'evil.zip'
        with zipfile.ZipFile(out) as zin, zipfile.ZipFile(bad, 'w') as zout:
            for item in zin.infolist():
                zout.writestr(item, zin.read(item.filename))
            zout.writestr('../escape.txt', 'x')
        with self.assertRaises(SystemExit):
            config_unpack.unpack(bad)


if __name__ == '__main__':
    unittest.main()
