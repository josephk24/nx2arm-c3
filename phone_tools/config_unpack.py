#!/usr/bin/env python3
"""导入配置档案包：校验之后并存为一个新配置文件夹——不合并、不覆盖，取消或失败零残留。

    python3 $NX2A_REPO/tools/config_unpack.py <zip>

落地语义（定稿，见 device-build-configs）：包是某个游戏配置的完整文件夹，导入没有「合并」这个动作。
校验通过的配置在 configs/ 下落成一个以导入时间命名的新文件夹（<tid>--<导入时间>，原子改名就位）；
本机已有内容逐文件相同的配置时不动；本地已有的攻关文档不覆盖。任何一步失败，暂存区清除，
configs/ 与导入前逐字节一致。
"""
import argparse
import hashlib
import json
import os
import shutil
import sys
import time
import zipfile
from pathlib import Path

sys.path.insert(0, str(Path(__file__).resolve().parent))
from nx2a_common import add_json, emit, fail  # noqa: E402
from gamespec_pack import refuse_reason  # noqa: E402

sys.path.insert(0, os.environ.get('NX2A_REPO', ''))
from porter import config_store  # noqa: E402

MANIFEST = 'manifest.json'
SPEC = 'spec.md'
MAX_PACKAGE_BYTES = 200 << 20   # 解压后总大小的上限：配置包是文本与小表，200MB 绰绰有余


def read_package(zip_path, staging):
    """把包解进暂存区并校验：schema、逐文件 sha256、红线路径。返回 (清单, 内容文件表)。包不合法就拒。"""
    zip_path = Path(zip_path)
    if not zip_path.is_file():
        fail(f'{zip_path} 不是一个文件')
    try:
        with zipfile.ZipFile(zip_path) as zf:
            total = 0
            for info in zf.infolist():
                parts = Path(info.filename).parts
                if info.filename.startswith('/') or '..' in parts:
                    fail(f'{info.filename}：路径越界')
                total += info.file_size   # 解压前累计原始大小：炸弹包在落盘前拒
                if total > MAX_PACKAGE_BYTES:
                    fail(f'包解出来超过 {MAX_PACKAGE_BYTES // 2**20}MB：不认')
            zf.extractall(staging)
    except zipfile.BadZipFile:
        fail(f'{zip_path.name} 不是一个 zip')
    man_path = staging / MANIFEST
    if not man_path.is_file():
        fail(f'包里缺 {MANIFEST}：这不是一个配置档案包')
    try:
        man = json.loads(man_path.read_text(encoding='utf-8'))
    except ValueError:
        fail(f'包里的 {MANIFEST} 读不懂')
    if man.get('schema') not in (config_store.SCHEMA, config_store.SCHEMA_V1):
        fail(f'清单的 schema 不认：{man.get("schema")!r}')
    man = config_store.migrate_manifest(man)   # v1 包读成 v2（base_refs 三态化），落地统一写 v2
    game = str(man.get('game', '')).upper()
    if not config_store.TID.match(game):
        fail('清单里没有合法的 game（title ID）：认不出这是哪一局')
    files = man.get('files', {})
    if not files:
        fail('清单里没有内容文件：这是一个空配置')
    for rel, want in files.items():
        if not rel.startswith(('profile/', 'overlay/')):
            fail(f'{rel}：内容文件的键必须以 profile/ 或 overlay/ 开头，别的位置带不了')
        target = rel.split('/', 1)[1]
        bad = refuse_reason(target)
        if bad:
            fail(bad)
        if rel.startswith('overlay/') and config_store.overlay_target(target) is None:
            fail(f'{target}：overlay 只装引擎（nxnative/）与移植器（porter/）的改动，别的位置带不了')
        path = staging / rel
        if not path.is_file():
            fail(f'清单里列了 {rel}，但包里没有它')
        got = hashlib.sha256(path.read_bytes()).hexdigest()
        if got != str(want).lower():
            fail(f'{rel} 的 sha256 与清单记的对不上：包被改过或传坏了')
    return man, files


def unpack(zip_path):
    root = config_store.configs_root()
    if root is None:
        fail('没有配置目录（NX2A_CONFIGS）：这个命令只在手机上用')
    root.mkdir(parents=True, exist_ok=True)
    staging = root / f'.import-{os.getpid()}'
    shutil.rmtree(staging, ignore_errors=True)
    staging.mkdir()
    try:
        man, files = read_package(zip_path, staging)
        game = man['game'].upper()
        digest = config_store.digest_of(files)   # 包侧：清单摘要已过逐文件 sha 校验，等于现内容
        for c in config_store.list_configs(root, game):
            # 本机侧用现内容摘要（config_digest），不用清单旧值：改了文件没 record 时旧值会误判
            if config_store.config_digest(c['folder']) == digest:
                return {'game': game, 'result': 'same', 'config': c['name'], 'title': c['title']}
        # 落成新配置：标题是导入时间（定稿：不拿 tid 或原标题当标题），原标题/描述进描述
        now = time.strftime('%Y-%m-%d %H:%M')
        title = f'导入 {now}'
        description = man.get('description', '') or man.get('title', '')
        label = time.strftime('%Y%m%d-%H%M%S')
        target = root / config_store.folder_name(game, label)
        n = 2
        while target.exists():
            target = root / config_store.folder_name(game, f'{label}-{n}')
            n += 1
        land = staging / '.land'
        (land / config_store.PROFILE_DIR).mkdir(parents=True)
        (land / config_store.OVERLAY_DIR).mkdir(parents=True)
        for rel in files:
            dst = land / rel
            dst.parent.mkdir(parents=True, exist_ok=True)
            shutil.copy2(staging / rel, dst)
        landed_man = dict(man)
        landed_man['title'] = title
        landed_man['description'] = description
        landed_man['source'] = 'import'
        landed_man['updated_at'] = time.strftime('%Y-%m-%dT%H:%M:%S')
        (land / MANIFEST).write_text(json.dumps(landed_man, indent=2, ensure_ascii=False) + '\n', encoding='utf-8')
        os.rename(land, target)   # 原子就位：要么整个在，要么不在
        # 攻关文档随配置沉淀：落在配置文件夹里（不再写回案卷目录——文档跟着构建包走）
        spec = 'none'
        src_spec = staging / SPEC
        if src_spec.is_file():
            shutil.copy2(src_spec, target / SPEC)
            spec = 'landed'
        return {'game': game, 'result': 'parked', 'config': target.name, 'title': title, 'spec': spec}
    finally:
        shutil.rmtree(staging, ignore_errors=True)


def main():
    parser = argparse.ArgumentParser(description='导入配置档案包（并存，不合并）')
    parser.add_argument('zip', help='配置档案包（zip）')
    add_json(parser)
    args = parser.parse_args()

    result = unpack(args.zip)
    lines = [f"{result['game']}: {result['result']}（{result.get('title', '')}）"]
    if result['result'] == 'same':
        lines.append('  本机已有内容相同的配置：没动')
    if result['result'] == 'parked':
        lines.append('  已并存为新配置：构建页的下拉里能选它')
    if result.get('spec') == 'landed':
        lines.append('  攻关文档随配置落进配置文件夹')
    emit(args, result, '\n'.join(lines))


if __name__ == '__main__':
    main()
