#!/usr/bin/env python3
"""Build one config archive per game out of the upstream's unmerged feat(profile/game) PRs.

The upstream (shirai91/nx2android) ships game ports as PRs; the ones never merged do not
travel to this line through the sync. Each such PR becomes a build config the
device-build-configs line imports: one title ID, one folder - the PR's profile tables under
profile/, its engine files as full copies under overlay/, and (only when the PR changed it)
the porter carried as a three-way merge onto this line's own phone pipeline (the front
file this line owns goes through the same merge). Zip it, import it on the phone, pick it
on the build page, and that game builds with the PR's own code and tuning - other games
are not touched, the config folder is the isolation.

    python3 devtools/upstream_config_packages.py                       # report in, packages out
    python3 devtools/upstream_config_packages.py --pr 720 --pr 483     # named PRs only
    python3 devtools/upstream_config_packages.py --include-superseded  # also the folded ones
    python3 devtools/upstream_config_packages.py --out /tmp/pkg --json

The PR inventory comes from the report (my-docs/upstream-feat-profile-pr-files.md, parsed
for PR number, status, title and the per-PR file list); the PR heads are fetched from
upstream as refs/pull/N/head. The repository tree is never written: packages land in the
output folder, the report and the generated index stay the record.
"""
import argparse
import hashlib
import json
import re
import subprocess
import sys
import tempfile
import time
import zipfile
from pathlib import Path

REPO = Path(__file__).resolve().parent.parent
DEFAULT_REPORT = REPO / 'my-docs' / 'upstream-feat-profile-pr-files.md'
DEFAULT_OUT = Path.home() / 'Downloads' / 'upstream-config-packages'
UPSTREAM = 'upstream'
ARM = 'arm'

SCHEMA = 'nx2a.config.v1'
TID = re.compile(r'^nxnative/dm/games/([0-9A-Fa-f]{16})/')
TITLE_PREFIX = re.compile(r'^feat(?:\([^)]*\))?:\s*')

# What the PR changed that a device build never reads: the root docs and report images,
# the root tests, the engine's own test files, this line's skill notes, the desktop
# packaging scripts and upstream's agent docs. The profile tables' own README/ANDROID.md
# travel with the profile (the profile dir is read whole by the build).
SKIP_EXACT = {'README.md', 'nxnative/dm/games/README.md'}
SKIP_SUBSTR = ('/tests/',)
SKIP_PREFIXES = ('tests/', 'docs/', '.claude/', 'nxnative/scripts/', 'nxnative/docs/')

# Shared files this line owns its own version of: the porter (the PC pipeline vs the phone
# pipeline) and the front. Their PR deltas are merged onto ours, never copied over them.
MERGE_PATHS = {'nxnative/dm/android/front_android.c'}

# PRs closed because a later PR carries their content: not a package of their own.
SUPERSEDED = {403: 'folded into #411 (its XC2 files travel there, extended)'}

# The device's own red lines (tools/gamespec_pack.py): a config archive never carries
# keys or game files. Enforced here at build time so a bad package never exists.
FORBIDDEN_NAMES = ('prod.keys', '.keys')
FORBIDDEN_SUFFIXES = ('.nsp', '.nsz', '.xci', '.xcz', '.nca', '.nso')
OVERLAY_ROOTS = ('nxnative/', 'porter/')


class GitError(Exception):
    pass


def git(*args, binary=False):
    out = subprocess.run(['git', *args], cwd=REPO, capture_output=True)
    if out.returncode != 0:
        raise GitError(out.stderr.decode('utf-8', 'replace').strip())
    return out.stdout if binary else out.stdout.decode('utf-8', 'replace')


def blob(ref, path):
    """The file's bytes at a ref, or None when it does not exist there."""
    out = subprocess.run(['git', 'show', f'{ref}:{path}'], cwd=REPO, capture_output=True)
    if out.returncode == 0:
        return out.stdout
    return None


def sha256(data):
    return hashlib.sha256(data).hexdigest()


def parse_report(path):
    """[(number, status, title, [(repo path, plus, minus)])] out of the report tables."""
    head_re = re.compile(r'^### #(\d+) \[(OPEN|MERGED|CLOSED)\] (.+)$')
    row_re = re.compile(r'^\|\s*`([^`]+)`\s*\|\s*([^|]+?)\s*\|\s*\+(\d+)/-(\d+)\s*\|\s*$')
    prs, cur = [], None
    for line in Path(path).read_text(encoding='utf-8').splitlines():
        m = head_re.match(line)
        if m:
            cur = {'n': int(m.group(1)), 'status': m.group(2), 'title': m.group(3).strip(), 'files': []}
            prs.append(cur)
            continue
        if cur is not None:
            m = row_re.match(line)
            if m:
                cur['files'].append({'path': m.group(1), 'plus': int(m.group(3)), 'minus': int(m.group(4))})
    return prs


def route(path):
    """(bucket, arg): 'profile' -> (tid, path inside the profile dir), 'overlay' -> repo path,
    'merge' -> repo path (three-way onto ours), 'skip' -> reason."""
    m = TID.match(path)
    if m:
        return ('profile', (m.group(1).upper(), path[len(m.group(0)):]))
    if path in SKIP_EXACT:
        return ('skip', 'doc')
    if any(s in path for s in SKIP_SUBSTR) or any(path.startswith(p) for p in SKIP_PREFIXES):
        return ('skip', 'not read by a device build')
    if path.startswith('porter/') or path in MERGE_PATHS:
        return ('merge', path)
    if path.startswith('nxnative/dm/'):
        return ('overlay', path)
    if path.startswith('nxnative/'):
        return ('skip', 'desktop-side, outside the engine tree')
    return ('skip', 'not read by a device build')


def refuse_reason(rel):
    """Why this archive member may not exist; None when it is fine (the device's own rules)."""
    if rel.startswith('/') or '..' in Path(rel).parts:
        return f'{rel}: path escapes the archive'
    name = Path(rel).name.lower()
    if any(bad in name for bad in FORBIDDEN_NAMES):
        return f'{rel}: keys never enter an archive'
    if any(name.endswith(bad) for bad in FORBIDDEN_SUFFIXES):
        return f'{rel}: game files never enter an archive'
    if rel.startswith('overlay/'):
        target = rel[len('overlay/'):]
        if not target.startswith(OVERLAY_ROOTS):
            return f'{target}: an overlay may only patch the engine (nxnative/) or the porter (porter/)'
    return None


def three_way(ours, base, theirs):
    """The file merged onto ours, or None when the three-way does not apply cleanly.
    ours/base/theirs are bytes (any may be None: missing at that ref)."""
    if ours is None and base is None:
        return theirs          # a brand-new file: nothing of ours to lose
    if ours is None or base is None or theirs is None:
        return None
    if base == theirs:
        return ours            # the PR does not change it relative to the merge base
    if base == ours:
        return theirs          # we never touched it: theirs is the merge
    with tempfile.TemporaryDirectory() as d:
        d = Path(d)
        writes = {'ours': ours, 'base': base, 'theirs': theirs}
        for name, data in writes.items():
            (d / name).write_bytes(data)
        out = subprocess.run(['git', 'merge-file', '-p', str(d / 'ours'), str(d / 'base'), str(d / 'theirs')],
                             cwd=REPO, capture_output=True)
        if out.returncode == 0:
            return out.stdout
        if 0 < out.returncode < 255:
            return None        # conflicts: a human ports this one, the package notes it
        raise GitError(out.stderr.decode('utf-8', 'replace') or 'merge-file failed')


def pr_merge_base(pr_ref):
    return git('merge-base', f'{UPSTREAM}/main', pr_ref).strip()


def split_pr_files(pr):
    """The PR's file rows routed: profiles {tid: {rel: repo path}}, overlays [repo path],
    merges [repo path], skipped [(path, reason)]."""
    profiles, overlays, merges, skipped = {}, [], [], []
    for row in pr['files']:
        bucket, arg = route(row['path'])
        if bucket == 'profile':
            tid, rel = arg
            profiles.setdefault(tid, {})[rel] = row['path']
        elif bucket == 'overlay':
            overlays.append(row['path'])
        elif bucket == 'merge':
            merges.append(row['path'])
        else:
            skipped.append((row['path'], arg))
    return profiles, overlays, merges, skipped


def build_package(pr, tid, profile_map, overlays, merges, out_root, base_version, pr_refs):
    """One config folder + its zip. Returns an index record; never raises for a content
    problem - the problem lands in the record and the package stays honest about it."""
    pr_ref = pr_refs[pr['n']]
    notes, missing, merge_results = [], [], []
    folder = out_root / f'{tid}--upstream-pr{pr["n"]}'
    prof_dir = folder / 'profile' / tid

    def write(rel, data):
        target = folder / rel
        target.parent.mkdir(parents=True, exist_ok=True)
        target.write_bytes(data)

    # the profile tables, verbatim
    for rel, repo_path in sorted(profile_map[tid].items()):
        data = blob(pr_ref, repo_path)
        if data is None:
            missing.append(repo_path)
            continue
        write(f'profile/{tid}/{rel}', data)
    if not prof_dir.is_dir() or not any(prof_dir.iterdir()):
        return {'tid': tid, 'name': folder.name, 'pr': pr['n'], 'status': pr['status'],
                'title': pr['title'], 'dropped': 'no profile file exists at the PR head',
                'notes': notes, 'missing': missing}

    # the engine files, full copies of the PR head's versions
    overlay_paths = []
    for repo_path in sorted(overlays):
        data = blob(pr_ref, repo_path)
        if data is None:
            missing.append(repo_path)
            continue
        write(f'overlay/{repo_path}', data)
        overlay_paths.append(repo_path)

    # the porter and the front: merged onto this line's own files
    for repo_path in sorted(merges):
        base_ref = pr_merge_base(pr_ref)
        merged = three_way(blob(ARM, repo_path), blob(base_ref, repo_path), blob(pr_ref, repo_path))
        if merged is None:
            merge_results.append((repo_path, 'conflict'))
            delta = git('diff', f'{base_ref}..{pr_ref}', '--', repo_path, binary=True)
            note_name = f'pr{pr["n"]}--{repo_path.replace("/", "--")}.diff'
            notes_dir = out_root / 'porting-notes'
            notes_dir.mkdir(parents=True, exist_ok=True)
            (notes_dir / note_name).write_bytes(delta)
            notes.append(f'{repo_path}: 三方合并到本线自有文件冲突，未携带；上游增量见 porting-notes/{note_name}（基于 {base_ref[:12]} 手工移植）')
            continue
        write(f'overlay/{repo_path}', merged)
        overlay_paths.append(repo_path)
        kind = 'new file' if blob(ARM, repo_path) is None else 'merged'
        merge_results.append((repo_path, kind))

    # red lines: a forbidden member means the package does not exist
    members = ['manifest.json'] + [str(p.relative_to(folder)) for p in sorted(folder.rglob('*')) if p.is_file()]
    bad = [refuse_reason(m) for m in members]
    bad = [b for b in bad if b]
    if bad:
        return {'tid': tid, 'name': folder.name, 'pr': pr['n'], 'status': pr['status'],
                'title': pr['title'], 'dropped': '; '.join(bad), 'notes': notes,
                'missing': missing}

    # the manifest: content digests over what the folder holds, base refs over arm
    files = {}
    for p in sorted(folder.rglob('*')):
        if p.is_file():
            files[str(p.relative_to(folder))] = sha256(p.read_bytes())
    base_refs = {}
    for repo_path in sorted(set(overlay_paths)):
        ours = blob(ARM, repo_path)
        base_refs[repo_path] = sha256(ours) if ours is not None else ''
    now = time.strftime('%Y-%m-%dT%H:%M:%S')
    kind_cn = {'merged': '已并入', 'new file': '新文件', 'conflict': '冲突，未携带'}
    desc = f'上游未合并 PR #{pr["n"]}（{pr["status"]}）。'
    if merge_results:
        desc += 'porter/front 以三方合并并入本线自有文件：' + '；'.join(f'{Path(p).name}（{kind_cn[k]}）' for p, k in merge_results) + '。'
    if any(k == 'conflict' for _, k in merge_results):
        desc += '有冲突未携带，手工移植材料见 porting-notes/。'
    if missing:
        desc += f'有 {len(missing)} 个报表所列文件在 PR head 已不存在。'
    if blob(ARM, f'nxnative/dm/games/{tid}/android.tsv') is not None:
        desc += '本线代码树已有此游戏的档案：选此配置构建时，档案表按本包为准。'
    man = {'schema': SCHEMA, 'game': tid, 'title': TITLE_PREFIX.sub('', pr['title']),
           'description': desc, 'source': f'upstream-pr#{pr["n"]}', 'base_code_version': base_version,
           'created_at': now, 'updated_at': now, 'files': files, 'base_refs': base_refs}
    (folder / 'manifest.json').write_text(json.dumps(man, indent=2, ensure_ascii=False) + '\n', encoding='utf-8')

    # self-check: the manifest's digests must equal a fresh read of the folder
    reread = {}
    for p in sorted(folder.rglob('*')):
        if p.is_file() and p.name != 'manifest.json':
            reread[str(p.relative_to(folder))] = sha256(p.read_bytes())
    if reread != {k: v for k, v in files.items() if k != 'manifest.json'}:
        return {'tid': tid, 'name': folder.name, 'pr': pr['n'], 'status': pr['status'],
                'title': pr['title'], 'dropped': 'manifest digests do not match the folder', 'notes': notes}

    with zipfile.ZipFile(out_root / f'{folder.name}.zip', 'w', zipfile.ZIP_DEFLATED) as zf:
        zf.writestr('manifest.json', (folder / 'manifest.json').read_bytes())
        for rel in sorted(files):
            if rel != 'manifest.json':
                zf.write(folder / rel, rel)

    flags = []
    if not (prof_dir / 'game.tsv').is_file():
        flags.append('无 game.tsv（半成品档案）')
    return {'tid': tid, 'name': folder.name, 'pr': pr['n'], 'status': pr['status'],
            'title': pr['title'], 'profile': sum(1 for k in files if k.startswith('profile/')),
            'overlay': sum(1 for k in files if k.startswith('overlay/')),
            'merges': merge_results, 'notes': notes, 'missing': missing, 'flags': flags,
            'bytes': (out_root / f'{folder.name}.zip').stat().st_size}


def write_index(out_root, records, skipped_prs, base_version):
    lines = ['# 上游未合并 PR 配置包', '',
             f'生成于 {time.strftime("%Y-%m-%d %H:%M:%S")}，基线 {base_version}。',
             '来源报表：`my-docs/upstream-feat-profile-pr-files.md`；生成器：`devtools/upstream_config_packages.py`。',
             '每个包 = 一个 title ID 的构建配置：zip 推到手机后用 tools/config_unpack.py 导入，'
             '构建页下拉即可选中按 PR 的代码与调法出包。', '',
             f'共 {len(records)} 个包。', '']
    lines += ['| 包 | PR | 状态 | 档案 | overlay | porter/front | 备注 |',
              '|---|---|---|---|---|---|---|']
    for r in records:
        merge = '；'.join(f'{Path(p).name}({k})' for p, k in r.get('merges', [])) or '—'
        notes = r.get('flags', []) + [n for n in r.get('notes', [])]
        if r.get('missing'):
            notes.append(f'{len(r["missing"])} 个文件在 PR head 不存在')
        lines.append(f'| `{r["name"]}` | #{r["pr"]} | {r["status"]} | {r.get("profile", 0)} | '
                     f'{r.get("overlay", 0)} | {merge} | {"；".join(notes) or "—"} |')
    if skipped_prs:
        lines += ['', '## 未出包的 PR', '']
        for n, why in skipped_prs:
            lines.append(f'- #{n}：{why}')
    dropped = [r for r in records if r.get('dropped')]
    if dropped:
        lines += ['', '## 出包失败的 PR', '']
        for r in dropped:
            lines.append(f'- #{r["pr"]}（{r["name"]}）：{r["dropped"]}')
    (out_root / 'index.md').write_text('\n'.join(lines) + '\n', encoding='utf-8')


def main():
    global ARM
    parser = argparse.ArgumentParser(description='build config packages from the upstream unmerged PRs')
    parser.add_argument('--report', default=str(DEFAULT_REPORT), help='the PR file report to parse')
    parser.add_argument('--out', default=str(DEFAULT_OUT), help='where the packages land')
    parser.add_argument('--arm', default=ARM, help='this line\'s ref (the build baseline the packages assume)')
    parser.add_argument('--pr', action='append', type=int, default=[], help='only these PR numbers')
    parser.add_argument('--include-superseded', action='store_true', help='also package PRs folded into later ones')
    parser.add_argument('--json', action='store_true', help='machine-readable summary')
    args = parser.parse_args()

    ARM = args.arm

    report = Path(args.report)
    if not report.is_file():
        print(f'[RED] the report is missing: {report}', file=sys.stderr)
        return 2
    prs = parse_report(report)
    unmerged = [p for p in prs if p['status'] != 'MERGED']
    skipped_prs = []
    built = []
    for p in unmerged:
        if p['n'] in SUPERSEDED and not args.include_superseded:
            skipped_prs.append((p['n'], SUPERSEDED[p['n']]))
        else:
            built.append(p)
    if args.pr:
        built = [p for p in built if p['n'] in set(args.pr)]

    # the PR head refs must exist locally; fetch the missing ones in one go
    missing_refs = [p['n'] for p in built
                    if subprocess.run(['git', 'rev-parse', '--verify', '--quiet', f'{UPSTREAM}/pr/{p["n"]}^{{commit}}'],
                                      cwd=REPO, capture_output=True).returncode != 0]
    if missing_refs:
        refspecs = [f'refs/pull/{n}/head:refs/remotes/{UPSTREAM}/pr/{n}' for n in missing_refs]
        print(f'fetching {len(missing_refs)} PR heads from {UPSTREAM} ...')
        git('fetch', UPSTREAM, *refspecs)
    pr_refs = {p['n']: f'{UPSTREAM}/pr/{p["n"]}' for p in built}

    try:
        version = re.search(r"__version__\s*=\s*'([^']+)'", git('show', f'{args.arm}:porter/__init__.py')).group(1)
    except AttributeError:
        version = ''
    arm_sha = git('rev-parse', '--short', args.arm).strip()
    base_version = f'{version}@{arm_sha}'

    out_root = Path(args.out).expanduser()
    out_root.mkdir(parents=True, exist_ok=True)

    records = []
    for pr in built:
        profiles, overlays, merges, skipped = split_pr_files(pr)
        for tid in sorted(profiles):
            rec = build_package(pr, tid, profiles, overlays, merges, out_root, base_version, pr_refs)
            rec['skipped_files'] = skipped
            records.append(rec)
        if not profiles:
            records.append({'tid': '-', 'name': '-', 'pr': pr['n'], 'status': pr['status'],
                            'title': pr['title'], 'dropped': 'the PR carries no profile table'})

    ok = [r for r in records if not r.get('dropped')]
    write_index(out_root, records, skipped_prs, base_version)

    if args.json:
        print(json.dumps({'out': str(out_root), 'base_version': base_version,
                          'packages': records, 'skipped_prs': skipped_prs},
                         ensure_ascii=False, indent=2))
    else:
        print(f'{len(prs)} PRs in the report, {len(built)} packaged, {len(ok)} configs, '
              f'{len(skipped_prs)} superseded, {len(records) - len(ok)} failed')
        for r in records:
            if r.get('dropped'):
                print(f'  [RED] #{r["pr"]} {r["name"]}: {r["dropped"]}')
        merges = [(r['pr'], p, k) for r in records for p, k in r.get('merges', [])]
        conflicts = [(n, p) for n, p, k in merges if k == 'conflict']
        print(f'merges onto our own files: {len(merges) - len(conflicts)} applied, {len(conflicts)} conflicts')
        for n, p in conflicts:
            print(f'  [RED] #{n} conflict: {p} (the upstream delta is in porting-notes/)')
        print(f'output: {out_root}')
    return 0 if not [r for r in records if r.get('dropped')] else 1


if __name__ == '__main__':
    sys.exit(main())
