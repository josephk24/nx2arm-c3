#!/usr/bin/env python3
"""把存量的攻关档案（files/ + fix.md 的 overlay）迁移成构建配置文件夹。

    python3 $NX2A_REPO/tools/gamespec_migrate.py --game <title ID>   # 迁一局
    python3 $NX2A_REPO/tools/gamespec_migrate.py --all               # 全迁（一局失败不挡别的局）

迁移做什么：给这局建一个配置文件夹（标题「迁移 <日期>」），把 files/ 里的改动按位置分流——
nxnative/dm/games/<tid>/ 下的档案表进 profile/<tid>/，nxnative/ 下的其余文件以完整副本进 overlay/
（清单的 base_refs 记下主代码树侧的当时摘要，供漂移检查）。迁完在档案目录里写一个 MIGRATED 文件：
旧 overlay 只读保留，但不再参与构建——代码态从此在配置文件夹里。

红线与导出同一套：清单里写了游戏文件、密钥或越界路径，这一局就不迁，说清是哪一项。
"""
import argparse
import json
import os
import re
import shutil
import sys
import tempfile
import time
import zipfile
from pathlib import Path

sys.path.insert(0, str(Path(__file__).resolve().parent))
from nx2a_common import add_json, emit, fail, home  # noqa: E402
from gamespec_pack import refuse_reason, read_manifest, gamespec_dir, FILES, MANIFEST, SPEC  # noqa: E402

sys.path.insert(0, os.environ.get('NX2A_REPO', ''))
from porter import config_store  # noqa: E402

MIGRATED = 'MIGRATED'


def migrated(case: Path) -> bool:
    return (case / MIGRATED).is_file()


def split_path(tid: str, path: str):
    """一个 overlay 路径进配置的哪个部分：('profile', 配置内相对路径) 或 ('overlay', 代码树相对路径)。
    overlay 只装引擎（nxnative/）与移植器（porter/）的改动；别的位置（tools/、toolchain/ 在暂存树里是
    链接，写进去会逃逸回真工具树）不迁。上游老布局 profiles/<tid>/ 重映射进 profile/——档案表是修复的
    功能本体，不能按非构建输入拒掉。"""
    games_prefix = f'nxnative/dm/games/{tid}/'
    if path.startswith(games_prefix):
        return 'profile', path[len(games_prefix):]
    for old in (f'profiles/{tid}/', f'_profile/{tid}/'):   # 上游老布局与社区变体，重映射进 profile/
        if path.startswith(old):
            return 'profile', path[len(old):]
    if path.startswith(('nxnative/', 'porter/')):
        return 'overlay', path
    return None, None


# 设备构建不读的东西：进了包也是死重（与 devtools/upstream_config_packages.py 的丢弃规则同源）。
# tests 任意深度都算（引擎自带 nxnative/dm/host/tests/ 等）；env.txt 是数据包产物，任何深度都不算源码修复。
NON_BUILD_PREFIXES = ('tests/', 'nxnative/scripts/')


def non_build_input(path: str) -> bool:
    return (path.startswith(NON_BUILD_PREFIXES) or '/tests/' in path
            or path == 'env.txt' or path.endswith('/env.txt'))


def base_version_of(tool: Path) -> str:
    """适配版本：<porter 版本>@<工具树短 sha>（工具树不是 git 检出时只有版本号）。"""
    import subprocess
    from porter import __version__
    try:
        sha = subprocess.run(['git', 'rev-parse', '--short', 'HEAD'], cwd=tool,
                             capture_output=True, text=True, timeout=10).stdout.strip()
    except OSError:
        sha = ''
    return f'{__version__}@{sha}' if sha else __version__


def _land_config(root: Path, tool: Path, tid: str, plan: list, case: Path, files_dir: Path,
                 *, title: str, source: str, name_en: str = '', name_zh: str = '', label: str = ''):
    """plan（(part, rel, path) 列表）落成配置文件夹：档案表进 profile/、共享文件完整副本进 overlay/，
    overlay 的基线取 case/orig/（修复真正对着的旧代码——对当前树记基线会让漂移检查从此沉默），
    orig 缺失记 unknown（只进信息区）；spec.md（攻关文档）有则随配置走。返回 (folder, unknown 基线路径列表)。"""
    folder = config_store.new_config(root, tid, title=title, source=source,
                                     name_en=name_en, name_zh=name_zh, label=label,
                                     base_version=base_version_of(tool))
    for part, rel, path in plan:
        if part == 'profile':
            dst = folder / config_store.PROFILE_DIR / tid.upper() / rel
        else:
            dst = folder / config_store.OVERLAY_DIR / rel
        dst.parent.mkdir(parents=True, exist_ok=True)
        shutil.copy2(files_dir / path, dst)
    man = config_store.read_manifest(folder)
    unknown = []
    for part, rel, path in plan:
        if part != 'overlay':
            continue
        orig = case / 'orig' / path
        if orig.is_file():
            man['base_refs'][rel] = {'state': 'exact', 'digest': config_store._sha256(orig)}
        else:
            man['base_refs'][rel] = {'state': 'unknown', 'digest': ''}
            unknown.append(rel)
    config_store.write_manifest(folder, man)
    config_store.record_files(folder, tool=tool, keep_base=True)
    spec = case / SPEC
    if spec.is_file():
        shutil.copy2(spec, folder / SPEC)
    return folder, unknown


def migrate_one(tid: str) -> dict:
    """一局：files/ overlay -> 一个配置文件夹。返回结果；不行就 fail（SystemExit）。"""
    case = gamespec_dir(tid)
    if not case.is_dir():
        fail(f'这局没有攻关档案：{case}')
    if migrated(case):
        return {'game': tid, 'result': 'already'}
    root = config_store.configs_root()
    tool = config_store.tool_root()
    if root is None or tool is None:
        fail('没有配置目录或代码树（NX2A_CONFIGS / NX2A_REPO）：这个命令只在手机上用')
    paths = read_manifest(case / MANIFEST)
    plan = []
    for path in paths:
        bad = refuse_reason(path)
        if bad:
            fail(bad)
        if not (case / FILES / path).is_file():
            fail(f'清单里列了 {path}，但 files/ 里没有它')
        part, rel = split_path(tid.upper(), path)
        if part is None:
            fail(f'{path}：配置文件夹带不了它（overlay 只装 nxnative/ 与 porter/ 的改动）')
        plan.append((part, rel, path))

    folder, unknown = _land_config(root, tool, tid, plan, case, case / FILES,
                                   title=f'迁移 {time.strftime("%Y-%m-%d")}', source='migrate')
    (case / MIGRATED).write_text(json.dumps(
        {'config': folder.name, 'date': time.strftime('%Y-%m-%d'),
         'note': 'the overlay is kept read-only; the code state lives in the config folder now'},
        indent=2, ensure_ascii=False) + '\n', encoding='utf-8')
    return {'game': tid, 'result': 'migrated', 'config': folder.name,
            'profile': sum(1 for p, _, _ in plan if p == 'profile'),
            'overlay': sum(1 for p, _, _ in plan if p == 'overlay'),
            'unknown_bases': unknown}


def _detect_case(root: Path):
    """gamespec 包的根：(case 目录, 包装目录名里的 tid 或 None)。认不出返回 (None, None)——
    两种合法布局：根直含 files/；内层恰好一个 <目录>/files/。多游戏合集等歧义不猜。"""
    if (root / FILES).is_dir():
        return root, None
    wrapped = [d for d in sorted(root.iterdir()) if d.is_dir() and (d / FILES).is_dir()]
    if len(wrapped) == 1:
        name = wrapped[0].name
        return wrapped[0], name.upper() if config_store.TID.match(name) else None
    return None, None


def _three_way(ours: bytes, base: bytes, theirs: bytes):
    """git merge-file 三方合并：干净返回合并结果，冲突/不可用返回 None（维护者侧合并，D7）。"""
    import subprocess
    with tempfile.TemporaryDirectory(prefix='nx2a-merge-') as td:
        d = Path(td)
        for name, data in (('ours', ours), ('base', base), ('theirs', theirs)):
            (d / name).write_bytes(data)
        try:
            out = subprocess.run(['git', 'merge-file', '-p', str(d / 'ours'), str(d / 'base'), str(d / 'theirs')],
                                 capture_output=True, timeout=60)
        except OSError:
            return None
        return out.stdout if out.returncode == 0 else None


def _merge_into(folder: Path, tid: str, plan: list, case: Path, files_dir: Path, tool: Path,
                *, detail: str) -> dict:
    """把新 gamespec 合并进已有配置（一 tid 一目录的更新流）：新文件就地新增；重叠文件做三方合并
    （base = 新包 orig，缺 orig 用工具树当前版本近似）——干净则合并入库，冲突保留现有版本并列入
    conflicts 给维护者；触及的 overlay 刷新基线，没碰的条目原样保留；provenance 追加来源链，
    spec.md 本地已有不覆盖。"""
    man = config_store.read_manifest(folder)
    overlaps, added, conflicts, merged_clean = [], [], [], []
    for part, rel, path in plan:
        dst = (folder / config_store.PROFILE_DIR / tid.upper() / rel if part == 'profile'
               else folder / config_store.OVERLAY_DIR / rel)
        incoming = (files_dir / path).read_bytes()
        if not dst.exists():
            added.append(f'{part}/{rel}')
            dst.parent.mkdir(parents=True, exist_ok=True)
            dst.write_bytes(incoming)
        elif dst.read_bytes() == incoming:
            overlaps.append(f'{part}/{rel}')   # 内容相同：no-op，但仍算重叠面里的一项
            continue
        else:
            overlaps.append(f'{part}/{rel}')
            orig = case / 'orig' / path
            base_path = orig if orig.is_file() else (tool / path if part == 'overlay' else None)
            merged = None
            if base_path is not None and base_path.is_file():
                merged = _three_way(dst.read_bytes(), base_path.read_bytes(), incoming)
            if merged is None:
                conflicts.append(f'{part}/{rel}')   # 合不动：保留现有版本，维护者人工来
                continue
            dst.write_bytes(merged)
            merged_clean.append(f'{part}/{rel}')
            if part == 'overlay':
                man['base_refs'][rel] = {'state': 'exact', 'digest': config_store._sha256(base_path)}
            continue
        if part == 'overlay':
            orig = case / 'orig' / path
            man['base_refs'][rel] = ({'state': 'exact', 'digest': config_store._sha256(orig)}
                                     if orig.is_file() else {'state': 'unknown', 'digest': ''})
    updates = man.setdefault('updates', [])
    updates.append({'detail': detail, 'at': time.strftime('%Y-%m-%dT%H:%M:%S')})
    spec = case / SPEC
    spec_result = 'none'
    if spec.is_file():
        if (folder / SPEC).exists():
            spec_result = 'kept-local'
        else:
            shutil.copy2(spec, folder / SPEC)
            spec_result = 'landed'
    config_store.write_manifest(folder, man)
    config_store.record_files(folder, tool=tool, keep_base=True)
    return {'overlaps': overlaps, 'added': added, 'conflicts': conflicts,
            'merged': merged_clean, 'spec': spec_result}


def ingest(source, root: Path, tool: Path, *, tid: str = '', name_en: str = '', name_zh: str = '',
           label: str = '', update: bool = False) -> dict:
    """把一个 gamespec 包（zip 或文件夹）收成配置目录里的一个配置文件夹。与设备端 migrate 同一套
    分流与红线；非构建输入（tests/、scripts/、env.txt）跳过并列入报告，不挡整包。title ID 无结构化
    来源（包装目录名不是 16 位 hex、根布局）时必须显式给 tid——不猜。"""
    source = Path(source)
    if not source.exists():
        fail(f'{source} 不存在')
    with tempfile.TemporaryDirectory(prefix='nx2a-ingest-') as td:
        if source.is_file():
            if not zipfile.is_zipfile(source):
                fail(f'{source.name} 不是一个 zip')
            with zipfile.ZipFile(source) as zf:
                for info in zf.infolist():
                    parts = Path(info.filename).parts
                    if info.filename.startswith('/') or '..' in parts:
                        fail(f'{info.filename}：路径越界')
                zf.extractall(td)
            src_root = Path(td)
        else:
            src_root = source
        case, wrapped_tid = _detect_case(src_root)
        if case is None:
            if any((src_root / n).exists() for n in ('main', 'backup')) or any(
                    d.is_dir() and any((d / n).exists() for n in ('main', 'backup'))
                    for d in src_root.iterdir() if d.is_dir()):
                fail('这个包是二进制 main 补丁，不是源码修复：源码配置体系不适用。'
                     '请作者改用源码修复流程出包（出包前先 --dry-run 预演）')
            fail('认不出包的布局（既无根 files/ 也无单一 <tid>/files/ 包装）：不猜，拒收')
        files_dir = case / FILES
        manifest = case / MANIFEST
        paths = read_manifest(manifest) if manifest.is_file() else sorted(
            p.relative_to(files_dir).as_posix() for p in files_dir.rglob('*') if p.is_file())
        tid = (tid or wrapped_tid or '').upper()
        if not config_store.TID.match(tid):
            # 结构化兜底：files/ 里的档案路径自带 tid（games/<tid>/ 或老布局 profiles/<tid>/），唯一才用
            found = {m.group(1).upper() for p in paths
                     for m in [re.match(r'(?:nxnative/dm/games|profiles)/([0-9A-Fa-f]{16})/', p)] if m}
            if len(found) == 1:
                tid = found.pop()
        if not config_store.TID.match(tid):
            fail('title ID 无结构化来源：用 --tid 显式指定（不从自由文本猜）')
        plan, skipped = [], []
        for path in paths:
            bad = refuse_reason(path)
            if bad:
                fail(bad)
            if not (files_dir / path).is_file():
                fail(f'清单里列了 {path}，但 files/ 里没有它')
            if non_build_input(path):
                skipped.append(path)
                continue
            part, rel = split_path(tid, path)
            if part is None:
                skipped.append(path)
                continue
            plan.append((part, rel, path))
        if not plan:
            fail('整包没有可用的构建输入（全是非构建输入或越界路径）')
        if update:
            target = root / tid
            if not target.is_dir():
                candidates = [c['folder'] for c in config_store.list_configs(root, tid)]
                if len(candidates) == 1:
                    target = candidates[0]
                elif not candidates:
                    fail(f'{tid} 在 {root} 下没有已有条目：--update 是合并进现有条目的，新游戏去掉 --update')
                else:
                    fail(f'{tid} 有 {len(candidates)} 个已有条目，先人工并成一个再 --update')
            report = _merge_into(target, tid, plan, case, files_dir, tool,
                                 detail=f'gamespec:{source.name if source.is_file() else source}')
            return {'game': tid, 'result': 'updated', 'config': target.name,
                    'profile': sum(1 for p, _, _ in plan if p == 'profile'),
                    'overlay': sum(1 for p, _, _ in plan if p == 'overlay'),
                    'skipped': skipped, **report}
        folder, unknown = _land_config(root, tool, tid, plan, case, files_dir,
                                       title=f'导入 {time.strftime("%Y-%m-%d")}', source='gamespec',
                                       name_en=name_en, name_zh=name_zh, label=label)
        return {'game': tid, 'result': 'ingested', 'config': folder.name,
                'profile': sum(1 for p, _, _ in plan if p == 'profile'),
                'overlay': sum(1 for p, _, _ in plan if p == 'overlay'),
                'skipped': skipped, 'unknown_bases': unknown}


def main():
    parser = argparse.ArgumentParser(description='把存量的攻关档案迁移成构建配置文件夹')
    parser.add_argument('--game', default='', help='那局的 title ID')
    parser.add_argument('--all', action='store_true', help='所有还没迁的局')
    parser.add_argument('--ingest', default='', metavar='包', help='把一个 gamespec 包（zip 或文件夹）收进配置目录')
    parser.add_argument('--update', action='store_true', help='目标 tid 已有条目时就地合并（一 tid 一目录），不并立')
    parser.add_argument('--tid', default='', help='包里没有结构化 title ID 时显式指定')
    parser.add_argument('--name-en', default='', help='游戏英文名（写进清单）')
    parser.add_argument('--name-zh', default='', help='游戏中文名（写进清单）')
    parser.add_argument('--label', default='', help='配置文件夹标签（默认时间戳）')
    parser.add_argument('--out', default='', help='配置目录（默认 NX2A_CONFIGS）')
    add_json(parser)
    args = parser.parse_args()

    if args.ingest:
        root = Path(args.out) if args.out else config_store.configs_root()
        tool = config_store.tool_root()
        if root is None or tool is None:
            fail('没有配置目录或代码树（--out / NX2A_CONFIGS / NX2A_REPO）')
        root.mkdir(parents=True, exist_ok=True)
        result = ingest(args.ingest, root, tool, tid=args.tid, name_en=args.name_en,
                        name_zh=args.name_zh, label=args.label, update=args.update)
        lines = [f"{result['game']}: {result['result']}（{result['config']}）",
                 f"  档案 {result['profile']} 项、overlay {result['overlay']} 项"]
        if result['skipped']:
            lines.append(f"  跳过非构建输入 {len(result['skipped'])} 项：{'、'.join(result['skipped'])}")
        if result.get('unknown_bases'):
            lines.append(f"  基线未知 {len(result['unknown_bases'])} 项（包没带 orig，只进信息区）")
        if result.get('overlaps'):
            lines.append(f"  与已有条目重叠 {len(result['overlaps'])} 项：{'、'.join(result['overlaps'])}")
        if result.get('merged'):
            lines.append(f"  三方合并干净 {len(result['merged'])} 项：{'、'.join(result['merged'])}")
        if result.get('conflicts'):
            lines.append(f"  合不动 {len(result['conflicts'])} 项（已保留现有版本，人工处理）：{'、'.join(result['conflicts'])}")
        if result.get('spec') == 'kept-local':
            lines.append('  已有攻关文档：原样保留')
        emit(args, result, '\n'.join(lines))
        return

    if not args.game and not args.all:
        fail('给 --game <title ID> 或 --all')
    tids = [args.game] if args.game else sorted(
        p.name for p in (home() / 'gamespec').iterdir()
        if p.is_dir() and (p / FILES).is_dir() and not migrated(p)) if (home() / 'gamespec').is_dir() else []
    results = []
    for tid in tids:
        try:
            results.append(migrate_one(tid))
        except SystemExit as e:
            results.append({'game': tid, 'result': 'failed', 'why': str(e)})
    failed = [r for r in results if r['result'] == 'failed']
    lines = [f"{r['game']}: {r['result']}" + (f"（{r.get('why', '')}）" if r['result'] == 'failed' else '')
             for r in results] or ['(nothing to migrate)']
    emit(args, {'results': results, 'failed': len(failed)}, '\n'.join(lines))
    if failed:
        raise SystemExit(1)


if __name__ == '__main__':
    main()
