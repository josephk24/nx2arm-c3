#!/usr/bin/env python3
"""AI 修复的落点：把修复写进这局的构建配置（configs/<tid>--<标签>/），主代码树全程不动。

    python3 $NX2A_REPO/tools/config_write.py start --game <title ID>            # 建或复用这局的工作配置
    python3 $NX2A_REPO/tools/config_write.py record --config <文件夹名>          # 改完内容后刷新清单
    python3 $NX2A_REPO/tools/config_write.py done --game <title ID>             # 攻关收尾：放串行锁

用法（修复阶段，每个连贯步骤一次）：
    1. start 拿到配置文件夹（已存在就复用——一局一个工作配置，构建下拉里不堆）。
       D6 串行：全机同一时间至多一个攻关——别局在修时 start 答 busy，这局排队等它收尾
    2. 改动以完整副本落进配置：共享文件 cp 进 overlay/（仓库相对路径），档案表写 profile/<tid>/
    3. record 刷新清单（逐文件摘要、三态基线、适配版本、updated_at），顺手给锁心跳
    4. 验证：python3 -m porter rebuild-runtime <数据包> --config <文件夹名>（暂存树构建）
    5. 收尾 done 放锁，排队的下一局开工；会话崩了锁两小时心跳不断自取接管

record 只刷新清单，不替你复制文件——复制是你干的（cp 就行），它保证清单与内容一致。
红线在这里守：配置里出现游戏文件、密钥或越界路径，record 拒并说清是哪一项。
"""
import argparse
import json
import os
import shutil
import sys
import time
from pathlib import Path

sys.path.insert(0, str(Path(__file__).resolve().parent))
from nx2a_common import add_json, emit, fail  # noqa: E402
from gamespec_migrate import base_version_of  # noqa: E402
from gamespec_pack import refuse_reason, gamespec_dir  # noqa: E402

sys.path.insert(0, os.environ.get('NX2A_REPO', ''))
from porter import config_store  # noqa: E402

SPEC = 'spec.md'
LOCK = '.fix-lock.json'
LOCK_TTL = 2 * 3600   # 心跳断了两小时的锁：攻关会话崩了，下一局接管（D6 串行）


def _lock_path(root):
    return Path(root) / LOCK


def _read_lock(root):
    try:
        return json.loads(_lock_path(root).read_text(encoding='utf-8'))
    except (ValueError, OSError):
        return None


def _write_lock(root, lock):
    _lock_path(root).write_text(json.dumps(lock, ensure_ascii=False) + '\n', encoding='utf-8')


def _now():
    return time.strftime('%Y-%m-%dT%H:%M:%S')


def _fresh(lock):
    try:
        beat = time.mktime(time.strptime(str(lock.get('beat', '')), '%Y-%m-%dT%H:%M:%S'))
    except (ValueError, TypeError, OverflowError):
        return False
    return time.time() - beat < LOCK_TTL


def take_lock(root, game):
    """D6 串行：全机同一时间至多一个攻关。别局的活锁在 → busy（委托排队：等它收尾再 start）；
    同局重入（一局的多步修复共一把锁）；心跳断了的死锁接管。"""
    lock = _read_lock(root)
    if lock and _fresh(lock) and lock.get('game') != game:
        fail(f'busy: {lock.get("game")} 的攻关进行中（锁自 {lock.get("at")}）：这局排队，等它收尾后再 start')
    at = lock.get('at') if lock and lock.get('game') == game and lock.get('at') else _now()
    _write_lock(root, {'game': game, 'at': at, 'beat': _now()})


def beat_lock(root, game):
    """record 顺手心跳：攻关还在干活，锁别被当死锁接管。"""
    lock = _read_lock(root)
    if lock and lock.get('game') == game:
        lock['beat'] = _now()
        _write_lock(root, lock)


def release_lock(root, game):
    """攻关收尾（done）：放锁，排队的下一局开工。锁不在或不属这局：不动（幂等）。"""
    lock = _read_lock(root)
    if lock and lock.get('game') == game:
        _lock_path(root).unlink(missing_ok=True)


def sync_spec(folder, game):
    """案卷的攻关文档同步进配置文件夹（沉淀跟着构建包走：导出/导入天然带上）。
    工作副本仍在案卷目录（诊断阶段的搜索与阅读都在那里），record 负责把最新版沉淀进来。"""
    src = gamespec_dir(game) / SPEC
    if src.is_file():
        shutil.copy2(src, Path(folder) / SPEC)
        return True
    return False


def roots():
    root = config_store.configs_root()
    if root is None:
        fail('没有配置目录（NX2A_CONFIGS）：这个命令只在手机上用')
    tool = config_store.tool_root()
    if tool is None:
        fail('没有代码树（NX2A_REPO）：这个命令只在手机上用')
    root.mkdir(parents=True, exist_ok=True)
    return root, tool


def cmd_start(a):
    root, tool = roots()
    game = a.game.upper()
    if not config_store.TID.match(game):
        fail(f'不是 title ID：{a.game!r}')
    take_lock(root, game)   # D6 串行：别局在修就 busy（委托排队），同局重入
    found = config_store.list_configs(root, game)
    if found and not a.new:
        chosen = found[0]   # 一局一个工作配置：复用最新的那份（构建下拉默认也是它）
        folder = chosen['folder']
        reused = True
    else:
        folder = config_store.new_config(
            root, game, title=a.title or 'AI 修复', source='ai-fix',
            description=a.description, base_version=base_version_of(tool))
        reused = False
    man = config_store.read_manifest(folder)
    return {'game': game, 'config': folder.name, 'title': man.get('title', ''),
            'reused': reused, 'path': str(folder)}


def scan_red_lines(folder, files):
    """配置内容逐项过红线；有一项不行就拒（与导出/导入同一把尺）。"""
    for rel in files:
        target = rel.split('/', 1)[1] if rel.startswith(('profile/', 'overlay/')) else rel
        bad = refuse_reason(target)
        if bad:
            fail(bad)
        if rel.startswith('overlay/') and config_store.overlay_target(target) is None:
            fail(f'{target}：overlay 只装引擎（nxnative/）与移植器（porter/）的改动，别的位置带不了')


def cmd_record(a):
    root, tool = roots()
    folder = root / a.config
    parsed = config_store.parse_name(a.config)
    if parsed is None or not folder.is_dir():
        fail(f'configs/ 下没有配置 {a.config}')
    files = config_store.content_files(folder)
    scan_red_lines(folder, files)
    man = config_store.record_files(folder, tool=tool, base_version=base_version_of(tool),
                                    keep_base=True)   # 首录之后的基线不随工具树动（漂移检查靠它）
    has_spec = sync_spec(folder, parsed[0])   # 攻关文档随配置沉淀（spec.md 不是内容文件，不进摘要）
    beat_lock(root, parsed[0])   # 攻关还在干活：心跳续上，锁不被当死锁接管
    return {'game': parsed[0], 'config': a.config, 'files': len(files),
            'digest': config_store.digest_of(files), 'updated_at': man.get('updated_at', ''),
            'spec': has_spec}


def cmd_done(a):
    root, _ = roots()
    game = a.game.upper()
    if not config_store.TID.match(game):
        fail(f'不是 title ID：{a.game!r}')
    release_lock(root, game)
    return {'game': game, 'released': True}


def main():
    parser = argparse.ArgumentParser(description='把 AI 修复写进这局的构建配置（主代码树不动）')
    add_json(parser)   # 顶层与子命令都收 --json（子命令用 SUPPRESS，不盖顶层的值）
    sub = parser.add_subparsers(dest='cmd', required=True)
    s = sub.add_parser('start', help='建或复用这局的工作配置')
    s.add_argument('--game', required=True, help='那局的 title ID')
    s.add_argument('--title', default='', help='配置的标题（新建时；默认「AI 修复」）')
    s.add_argument('--description', default='', help='配置的描述（新建时）')
    s.add_argument('--new', action='store_true', help='另起一份新配置（默认复用这局最新的那份）')
    s.add_argument('--json', action='store_true', default=argparse.SUPPRESS,
                   help='print the result as JSON instead of a table')
    r = sub.add_parser('record', help='内容改完后刷新清单（摘要、基线、适配版本、时间）')
    r.add_argument('--config', required=True, help='configs/ 下的配置文件夹名（start 打印的那个）')
    r.add_argument('--json', action='store_true', default=argparse.SUPPRESS,
                   help='print the result as JSON instead of a table')
    d = sub.add_parser('done', help='攻关收尾：放串行锁，排队的下一局开工')
    d.add_argument('--game', required=True, help='那局的 title ID')
    d.add_argument('--json', action='store_true', default=argparse.SUPPRESS,
                   help='print the result as JSON instead of a table')
    args = parser.parse_args()

    result = {'start': cmd_start, 'record': cmd_record, 'done': cmd_done}[args.cmd](args)
    if args.cmd == 'start':
        text = (f"{result['game']}: 工作配置 {result['config']}（{result['title']}）"
                + ('——复用已有的' if result['reused'] else '——新建的'))
    elif args.cmd == 'record':
        text = (f"{result['config']}: 清单已刷新（{result['files']} 个内容文件，摘要 {result['digest'][:16]}）"
                + ('，攻关文档已同步' if result.get('spec') else ''))
    else:
        text = f"{result['game']}: 攻关收尾，串行锁已放"
    emit(args, result, text)


if __name__ == '__main__':
    main()
