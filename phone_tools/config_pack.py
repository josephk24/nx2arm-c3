#!/usr/bin/env python3
"""把一局的构建配置导成配置档案包：配置文件夹的全部内容 + 攻关文档。

    python3 $NX2A_REPO/tools/config_pack.py --game <title ID>                      # 这局只有一个配置时
    python3 $NX2A_REPO/tools/config_pack.py --game <title ID> --config <文件夹名>   # 多个配置时点名
    python3 $NX2A_REPO/tools/config_pack.py --game <title ID> --out <zip>

包里是配置文件夹本身（manifest.json + profile/ + overlay/），攻关文档 spec.md 有就带上：拿到的人
导入后得到同一个配置的并存副本，直接能选来构建。导出的是快照：配置与档案本身不动。

红线守着这个包：配置里出现游戏文件、密钥或越界路径，这个包就不打——并说清是哪一项。
"""
import argparse
import json
import os
import sys
import zipfile
from pathlib import Path

sys.path.insert(0, str(Path(__file__).resolve().parent))
from nx2a_common import add_json, emit, fail, size_text  # noqa: E402
from gamespec_pack import refuse_reason, gamespec_dir  # noqa: E402

sys.path.insert(0, os.environ.get('NX2A_REPO', ''))
from porter import config_store  # noqa: E402

MANIFEST = 'manifest.json'
SPEC = 'spec.md'


def pick_config(root, game, name):
    """要导哪个配置：点名了用它；没点名而这局只有一个配置就用它；否则拒，列出候选。"""
    found = config_store.list_configs(root, game)
    if name:
        hit = [c for c in found if c['name'] == name]
        if not hit:
            fail(f'这局没有配置 {name}（configs/ 下找不到）')
        return hit[0]
    if not found:
        fail(f'这局没有构建配置：先用助手修出一个配置，或导入一个配置档案包')
    if len(found) > 1:
        names = '、'.join(c['name'] for c in found)
        fail(f'这局有 {len(found)} 个配置，用 --config 点名一个：{names}')
    return found[0]


def scan_red_lines(folder, files):
    """配置内容逐项过红线；有一项不行就拒。"""
    for rel in files:
        # 包内路径是 profile/... 与 overlay/...：红线看的是它落回代码树的位置
        target = rel.split('/', 1)[1] if rel.startswith(('profile/', 'overlay/')) else rel
        bad = refuse_reason(target)
        if bad:
            fail(bad)
        if rel.startswith('overlay/') and config_store.overlay_target(target) is None:
            fail(f'{target}：overlay 只装引擎（nxnative/）与移植器（porter/）的改动，别的位置带不了')
        if not (folder / rel).is_file():
            fail(f'清单里列了 {rel}，但配置文件夹里没有它')


def pack(game, name, out):
    root = config_store.configs_root()
    if root is None:
        fail('没有配置目录（NX2A_CONFIGS）：这个命令只在手机上用')
    chosen = pick_config(root, game, name)
    folder = chosen['folder']
    # 打包前先刷新清单：内容改了没 record 时，旧清单的摘要与实文件对不上，导入侧的逐文件
    # sha 校验会拒收自己的包。keep_base 保住漂移基线（首录的 orig 不随工具树动）。
    repo = os.environ.get('NX2A_REPO', '')
    config_store.record_files(folder, tool=Path(repo) if repo and Path(repo).is_dir() else None,
                              keep_base=True)
    man = config_store.read_manifest(folder)
    if not man:
        fail(f'{folder.name} 里没有读得懂的 {MANIFEST}')
    files = config_store.content_files(folder)
    scan_red_lines(folder, files)
    # 攻关文档有就带上：配置文件夹里那份是沉淀（record 同步进来的），案卷目录是旧数据的兜底
    spec = folder / SPEC
    if not spec.is_file():
        spec = gamespec_dir(game) / SPEC
    has_spec = spec.is_file()
    out.parent.mkdir(parents=True, exist_ok=True)
    with zipfile.ZipFile(out, 'w', zipfile.ZIP_DEFLATED) as zf:
        zf.writestr(MANIFEST, json.dumps(man, indent=2, ensure_ascii=False) + '\n')
        for rel in sorted(files):
            zf.write(folder / rel, rel)
        if has_spec:
            zf.write(spec, SPEC)
    return {'game': game, 'zip': str(out), 'bytes': out.stat().st_size,
            'config': chosen['name'], 'title': chosen['title'],
            'digest': config_store.digest_of(files),   # 刷新后的现内容摘要，不是清单旧值
            'spec': has_spec}


def main():
    parser = argparse.ArgumentParser(description='把一局的构建配置导成配置档案包')
    parser.add_argument('--game', required=True, help='那局的 title ID')
    parser.add_argument('--config', default='', help='导哪个配置（configs/ 下的文件夹名；这局只有一个配置时不用给）')
    parser.add_argument('--out', default='', help='zip 放在哪儿（默认：档案旁边）')
    add_json(parser)
    args = parser.parse_args()

    out = Path(args.out) if args.out else gamespec_dir(args.game).parent / f'{args.game}-config.zip'
    payload = pack(args.game, args.config, out)
    text = '\n'.join([
        f'packed {payload["zip"]} ({size_text(payload["bytes"])})',
        f'  配置: {payload["title"]}（{payload["config"]}）',
        f'  {SPEC}: ' + ('the case file' if payload['spec'] else '（这局没有攻关文档，包里不带）'),
        f'  摘要: {payload["digest"][:16]}',
    ])
    emit(args, payload, text)


if __name__ == '__main__':
    main()
