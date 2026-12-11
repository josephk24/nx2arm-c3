#!/usr/bin/env python3
"""把玩家拿到的 AI 修复包（gamespec zip）解到这一局的档案目录。

    python3 $NX2A_REPO/tools/gamespec_unpack.py --zip <包的位置>

包是导出侧 gamespec_pack.py 打的：spec.md、fix.md（清单）、files/、orig/、diff.patch。
title ID 从包名认，认不出来读 spec.md 里的 Case index row；两边都没有就说不清，不猜。

红线与导出侧共用 gamespec_pack.refuse_reason：游戏文件、密钥、绝对路径与 .. 一律拒收，
整包先验后解，绝不 write 一半。同局已有档案时不覆盖，解到 import/unpacked/ 的暂存处，
让助手自己看着合并。
"""
import argparse
import os
import re
import sys
import zipfile
from pathlib import Path

sys.path.insert(0, str(Path(__file__).resolve().parent))
from nx2a_common import add_json, emit, fail, home  # noqa: E402
from gamespec_pack import FILES, MANIFEST, ORIG, PATCH, SPEC, refuse_reason  # noqa: E402

# <title ID>-gamespec.zip；包被改过名时靠包内档案的 ids 兜底
NAME = re.compile(r'^([0-9A-F]{16})-gamespec\.zip$', re.IGNORECASE)
IDS = re.compile(r'"ids"\s*:\s*"([0-9A-Fa-f]{16})"')
BASED_ON = re.compile(r'^#\s*based on:', re.IGNORECASE)


def title_from_name(name):
    """包名里的 title ID；没有就是没有。"""
    match = NAME.match(Path(name).name)
    return match.group(1).upper() if match else None


def title_from_spec(text):
    """包内档案的 Case index row 里的 ids；没有就是没有。"""
    match = IDS.search(text)
    return match.group(1).upper() if match else None


def manifest_of(text):
    """清单里的相对路径（空行与注释不算）。"""
    return [line.strip() for line in text.splitlines()
            if line.strip() and not line.strip().startswith('#')]


def based_on_of(text):
    """清单开头的基准版本行，助手要拿它跟本机比。"""
    return next((line.strip() for line in text.splitlines()
                 if BASED_ON.match(line.strip())), '')


def safe_name(name):
    """zip 成员名归一化，并核对红线；返回它在档案目录里的落点名。"""
    clean = name.replace('\\', '/')
    bare = clean.rstrip('/')
    bad = refuse_reason(bare)
    if bad:
        fail(f'{name}：{bad}')
    known = (SPEC, MANIFEST, PATCH)
    if bare in known:
        return bare
    if bare in (FILES, ORIG) and clean.endswith('/'):
        return clean  # 显式目录条目：解包时跳过，落点由文件条目自己建
    for prefix in (FILES, ORIG):
        if clean.startswith(prefix + '/'):
            rest = clean[len(prefix) + 1:]
            bad = refuse_reason(rest.rstrip('/'))
            if bad:
                fail(f'{name}：{bad}')
            return clean
    fail(f'{name}：包里不认识的文件')


def inspect(zf):
    """先验整包：成员红线、重复名、档案里的 title ID；返回要落的文件与解析结果。"""
    entries = {}
    for info in zf.infolist():
        name = safe_name(info.filename)
        if name in entries:
            fail(f'{info.filename}：包里重名')
        entries[name] = info
    spec = zf.read(SPEC).decode('utf-8', errors='replace') if SPEC in entries else ''
    fix = zf.read(MANIFEST).decode('utf-8', errors='replace') if MANIFEST in entries else ''
    if not spec:
        fail('包里没有 spec.md：这不是一局的攻关档案')
    return entries, spec, fix


def target_dir(nx_home, game):
    """档案目录；同局已有档案时改用暂存处，绝不碰玩家已有的记录。"""
    case = nx_home / 'gamespec' / game
    if case.exists() and any(case.iterdir()):
        staging = nx_home / 'import' / 'unpacked' / game
        if staging.exists() and any(staging.iterdir()):
            fail(f'这一局已有档案，暂存处也有旧包：{staging}（先清理再导）')
        return staging, True
    return case, False


def unpack(zf, entries, target):
    """解包：解之前已经验过整包，落点再核一次，防符号链接之类的越界。"""
    base = target.resolve()
    written = []
    for name, info in sorted(entries.items()):
        if name.endswith('/'):
            continue
        path = target / name
        if os.path.commonpath([str(base), str(path.resolve())]) != str(base):
            fail(f'{name}：落点跑出了档案目录')
        path.parent.mkdir(parents=True, exist_ok=True)
        path.write_bytes(zf.read(info))
        written.append(name)
    return written


def main():
    parser = argparse.ArgumentParser(description='把 AI 修复包解到一局的档案目录')
    parser.add_argument('--zip', required=True, help='玩家选中的那个包')
    add_json(parser)
    args = parser.parse_args()

    source = Path(args.zip)
    if not source.is_file():
        fail(f'找不到这个包：{source}')
    with zipfile.ZipFile(source) as zf:
        entries, spec, fix = inspect(zf)
        game = title_from_name(source.name) or title_from_spec(spec)
        if not game:
            fail('说不清是哪一局：包名里没有 title ID，档案里也没有 ids')
        target, conflict = target_dir(home(), game)
        written = unpack(zf, entries, target)

    manifest = manifest_of(fix)
    payload = {
        'game': game,
        'zip': str(source),
        'dir': str(target),
        'conflict': conflict,
        'files': sorted(written),
        'manifest': manifest,
        'based_on': based_on_of(fix),
    }
    lines = [
        f'unpacked {source} -> {target}',
        f'  game: {game}',
        f'  {MANIFEST}: {len(manifest)} file(s) listed',
    ]
    if payload['based_on']:
        lines.append(f'  based on: {payload["based_on"][2:].strip()}')
    if conflict:
        lines.append(f'  CONFLICT: this game already has a case; the pack is in staging, merge it by hand')
    emit(args, payload, '\n'.join(lines))


if __name__ == '__main__':
    main()
