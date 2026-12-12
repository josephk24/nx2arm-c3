# The command line (python -m porter …). Every command the GUI uses is here, so a port runs the same headless. Exit codes: 0 done, 1 error, 130 interrupted.
import argparse, json, os, sys, time
from pathlib import Path

from porter.phone_port import Options, PhonePort, inspect as phone_inspect, all_entries


def _parser():
    ap = argparse.ArgumentParser(prog='porter.phone_cli', description="The phone app's porter: the port runs on this phone (docs/TROUBLESHOOTING.md has the layout).")
    sub = ap.add_subparsers(dest='cmd', required=True)
    d = sub.add_parser('doctor', help='check the tools a port needs'); d.add_argument('--json', action='store_true'); d.add_argument('-k', '--keys')
    p = sub.add_parser('profiles', help='list the games the tool can port'); p.add_argument('--all', action='store_true', help='also the iOS profiles not ported to Android'); p.add_argument('--json', action='store_true')
    p.add_argument('action', nargs='?', choices=('list', 'import'), default='list', help='list the profiles, or import a package of them')
    p.add_argument('package', nargs='?', help='the profiles package to import (a zip of the game profile folders), with "import"')
    i = sub.add_parser('inspect', help='what a game holds and whether it can be ported'); i.add_argument('folder', help="the game's folder, or one dump file (a merged NSP / XCI carries the base game, update and DLC)"); i.add_argument('--json', action='store_true')
    i.add_argument('-k', '--keys', help='prod.keys (default: the configured one): reads the title ID of a dump with no [title ID] in its name')
    po = sub.add_parser('port', help='make the data pack (the phone app runs the game)')
    po.add_argument('folder', help="the game's folder, or one dump file: its base game NSP / XCI / NSZ / XCZ, updates and DLC (a merged NSP / XCI carries them all)")
    po.add_argument('-k', '--keys', help='prod.keys (default: the configured one)')
    po.add_argument('-o', '--out', help='folder for the data pack (default: the game folder)')
    po.add_argument('-p', '--version', default='', help='version to pack, v<N> (default: the newest in the folder)')
    po.add_argument('-l', '--language', default='', help='game language, a code, a name or system (default: English)')
    po.add_argument('--app-name', default='', help='the app\'s name on the device (default: the game\'s name)')
    po.add_argument('--config', default='', help="the build config to port with (a configs/ folder name, or 'main'; default: main)")
    mode = po.add_mutually_exclusive_group()
    mode.add_argument('--app', action='store_true', dest='app',
                      help="the nx2android app's mode (the default): no APK and no install step — the data pack carries the host "
                           "(libdmhost.so), the Vulkan drivers and the icon, and the app runs the game itself")
    mode.add_argument('--game-apk', action='store_false', dest='app',
                      help="the fork's legacy path: a per-game APK as well (a separate app per game, installed over adb); unmaintained here — "
                           "--install, --replace-signer, --package and --vercode-offset belong to it")
    po.set_defaults(app=True)
    po.add_argument('--install', action='store_true', help='install the APK on the connected device afterwards (with --game-apk)')
    po.add_argument('--device', default='', help='adb serial of the device to install on (with --game-apk)')
    po.add_argument('--replace-signer', action='store_true', help='uninstall an app of the same package signed with another key first (deletes its saves) (with --game-apk)')
    po.add_argument('--debug', action='store_true', help='a development build: debug information, debuggable, DM_CTL key presses')
    po.add_argument('--experimental', action='store_true', help='try a game not ported to Android yet (a profile guessed from a survey of its files; it may not start)')
    po.add_argument('--package', default='', help="the app's package instead of the profile's (a test install beside another build of the game) (with --game-apk)")
    po.add_argument('--native-keyboard', action='store_true', help='use the Android Unicode keyboard (requires JDK and Android SDK platform/build-tools)')
    po.add_argument('--external-display', action='store_true', help='build the external-screen gamepad activity (requires Android SDK platform and build-tools)')
    po.add_argument('--fps60', action='store_true', help='60 fps: the profile\'s own frame-rate cap, else the community\'s FPSLocker-Warehouse config of the game\'s build, fetched from GitHub')
    po.add_argument('--touch', action='store_true',
                    help='a game played by touch: the on-screen gamepad starts hidden, so every touch but the menu button\'s goes to the game (the pause menu shows it again; '
                         'the first launch\'s default: the app keeps the player\'s own settings)')
    po.add_argument('--no-menu-button', action='store_true',
                    help='no on-screen menu button (DM_MENU_BUTTON=0 in env.txt): the Back gesture or key, or a controller\'s Home/Menu key, opens the pause menu; '
                         'it needs a port again (or env.txt edited) to show the button again')
    po.add_argument('--mt-replay', action='store_true',
                    help='multithread replay: the game\'s Vulkan commands are recorded on a thread of their own (DM_VK_MT_REPLAY=1 in env.txt), for a game whose replay '
                         'thread holds its frame rate back; it needs a port again (or env.txt edited) to turn off')
    po.add_argument('--vulkan-driver', default=None, metavar='FILE',
                    help='an arm64 Vulkan driver library (.so, such as Mesa\'s Turnip for Adreno) to pack in the data pack and use instead of the device\'s own driver '
                         '(DM_VK_DRIVER in env.txt); the app falls back to the device\'s driver when the library does not load. A library not named lib*.so '
                         '(vulkan.purple.so) is packed as lib<name>, the only names Android extracts. A profile with vulkan_driver turnip gets Turnip without it (porter config turnip); '
                         '"system" keeps the device\'s driver')
    po.add_argument('--vulkan-driver-dir', default=None, metavar='DIR',
                    help='a folder of arm64 Vulkan driver libraries (.so, such as Mesa\'s Turnip for Adreno): the pack carries them all and the app\'s configuration panel lets '
                         'the player pick one (the device\'s own driver is the first choice); needs --vulkan-driver or this folder alone')
    po.add_argument('--shared-font', default=None, metavar='FILE',
                    help='a TrueType font (.ttf, one font, not a collection) to pack as the system font the game asks for, instead of the device\'s Roboto: one with CJK '
                         'characters shows the Chinese and Korean text of a game that draws it with the system font (DM_SHARED_FONT in env.txt); never shipped with the tool')
    po.add_argument('--firmware', default=None, metavar='DIR',
                    help="a folder of your console's system content files (.nca: its firmware dump, NAND SYSTEM Contents/registered) for a game that reads system data "
                         "(android.tsv sysdata: Mario Kart 8 Deluxe's Mii heads come from MiiModel); never shipped with the tool (default: the configured one)")
    po.add_argument('--vercode-offset', type=int, default=None, metavar='N',
                    help='add N (0-65535) to the APK\'s versionCode, so a rebuild of the same game version installs over a build with a higher one and keeps its saves '
                         '(default: $NX2A_VERCODE_OFFSET, else 0) (with --game-apk)')
    po.add_argument('--alias-headroom', type=int, default=None, metavar='GB',
                    help='GB (0-48) of extra guest address space (the alias region) for a game with virtual address memory, for a game whose log shows '
                         '"AllocateAddressRegion refused (0x1803)" before it crashes; it uses no memory (default: 8 for a game version the profile was not '
                         'brought up on, none for one it was)')
    _romfs_at(po, 'with --install: ')
    po.add_argument('--low-mem', action='store_true',
                    help='low-memory devices: the shader translation runs with at most two workers (the number follows the memory the device has '
                         'free anyway; this caps it): slower, but a phone with little memory free survives the build')
    po.add_argument('--jobs', type=int, default=os.cpu_count() or 8)
    po.add_argument('--progress', default='auto', choices=('auto', 'bar', 'lines', 'json', 'off'), help='json: one JSON event per line, for the GUI')
    sk = sub.add_parser('c3-kill', help="Crysis 3: the silent kill's distance and angle, written into the extracted RomFS")
    sk.add_argument('romfs'); sk.add_argument('--dist', default='3.0'); sk.add_argument('--angle', default='360'); sk.add_argument('--game', default='0100CD3010AE2000')
    rt = sub.add_parser('rebuild-runtime', help='rebuild a pack runtime without the original game files')
    rt.add_argument('pack')
    rt.add_argument('--jobs', type=int, default=os.cpu_count() or 8)
    rt.add_argument('--config', default='',
                    help="the build config to compile with (a configs/ folder name, or 'main'); "
                         'default: the config the pack was built from')
    rt.add_argument('--progress', choices=('json', 'lines'), default='lines')
    ins = sub.add_parser('install', help='install a port made earlier'); ins.add_argument('data', help='the data pack folder (<App>-data)'); ins.add_argument('--apk', help='the APK (default: <App>.apk beside the pack)')
    ins.add_argument('--device', default=''); ins.add_argument('--replace-signer', action='store_true'); ins.add_argument('--progress', default='auto', choices=('auto', 'bar', 'lines', 'json', 'off'))
    _romfs_at(ins)
    dv = sub.add_parser('devices', help='the devices adb sees'); dv.add_argument('--json', action='store_true')
    t = sub.add_parser('tools', help='list, or download, the missing tools (Android NDK, .NET SDK, platform-tools) from Google and Microsoft')
    t.add_argument('--download', action='store_true', help='download and unpack them into the nx2android folder (you accept their licenses)')
    t.add_argument('--only', default='', help='these instead of the missing ones: ndk, dotnet, adb (comma-separated)'); t.add_argument('--json', action='store_true')
    t.add_argument('--progress', default='auto', choices=('auto', 'bar', 'lines', 'json', 'off'))
    c = sub.add_parser('config', help='show or change the saved settings'); c.add_argument('key', nargs='?'); c.add_argument('value', nargs='?')
    sv = sub.add_parser('saves', help="a game's save between the device and this PC: list, export, import (a console's save too)")
    svs = sv.add_subparsers(dest='saves_cmd', required=True)
    sa = svs.add_parser('apps', help='the ported games installed on the device')
    sl = svs.add_parser('list', help="the save folders in the app's files folder (saves/), newest first")
    se = svs.add_parser('export', help="the game's save to a folder here: a fresh export (the app is stopped, started to export, and ends), or --name one already there")
    se.add_argument('dest', nargs='?', default='.', help='the folder to put it in (default: here)'); se.add_argument('--name', default='', help='a save folder on the device instead of a fresh export')
    si = svs.add_parser('import', help="a save folder or .zip as the game's save (a console's, as its save tools copy it, or an export); the save it replaces is exported first on the device")
    si.add_argument('src', help='the save folder (its files at the top, as the game keeps them) or a .zip of it; <folder>.device beside it is the device save')
    si.add_argument('--name', default='', help="its folder name on the device (default: the folder's or the .zip's)")
    for x in (sa, sl, se, si):
        x.add_argument('--device', default='', help='adb serial (default: the configured device, else the only one)'); x.add_argument('--json', action='store_true')
        if x is not sa: x.add_argument('--package', default='', help='the app (default: the only ported game installed)')
    dr = sub.add_parser('driver', help='another Vulkan driver for a port on the device, without the game files: its APK is rebuilt with the library and signed again (the saves stay)')
    drg = dr.add_mutually_exclusive_group(required=True)
    drg.add_argument('library', nargs='?', help='the driver library (.so, such as Mesa\'s Turnip); the app must have been ported with --vulkan-driver once')
    drg.add_argument('--system', action='store_true', help='no driver library: the device\'s own driver')
    dr.add_argument('--package', default='', help='the app (default: the only ported game installed)')
    dr.add_argument('--device', default='', help='adb serial (default: the configured device, else the only one)'); dr.add_argument('--json', action='store_true')
    hs = sub.add_parser('host', help="a port on the device brought to this version's host, without the game files: its libdmhost.so is built again from the profile (the saves and the game's data stay)")
    hs.add_argument('--package', default='', help='the app (default: the only ported game installed)')
    hs.add_argument('--device', default='', help='adb serial (default: the configured device, else the only one)')
    hs.add_argument('--jobs', type=int, default=os.cpu_count() or 8); hs.add_argument('--json', action='store_true')
    ex = sub.add_parser('export-apk', help='the game as a standalone APK: the host for a NativeActivity of its own, and the APK that ties it to its data folder')
    ex.add_argument('data', help='the data folder (a self-sufficient export of the data pack: the manifest, the icon, the theme and the game\'s files)')
    ex.add_argument('--out', required=True, help='the APK to write')
    ex.add_argument('--key', required=True, help='the signing key (the app\'s own: every exported game shares it, so a rebuild installs over the one before)')
    ex.add_argument('--driver', default='', help='the Vulkan driver library the APK carries (the host loads it from the APK\'s own library folder); without one the game runs on the device\'s own driver')
    ex.add_argument('--vercode-offset', type=int, default=0, help='the versionCode offset (the app counts the exports of the same game, so a later one installs over an earlier one)')
    ex.add_argument('--package', default='', help='the exported game\'s package name (the manifest\'s by default; it decides the app\'s identity and its own files folder)')
    ex.add_argument('--version-name', default='', help='the version the player sees (the manifest\'s game version by default; display only — the versionCode keeps the Switch version + offset)')
    ex.add_argument('--jobs', type=int, default=os.cpu_count() or 8)
    ex.add_argument('--progress', choices=('json', 'lines'), default='lines')
    return ap


def _romfs_at(p, when=''):   # install's --romfs-at / --romfs-push (porter/install.py)
    p.add_argument('--romfs-at', default=None, metavar='FOLDER',
                   help=when + 'read the game\'s RomFS from this folder on the device (e.g. /sdcard/Games/<game>/romfs, a dump another app also reads, or a folder on the SD card) '
                        'instead of a copy in the app\'s files folder: the folder must hold exactly the pack\'s RomFS (names and sizes, and the content of a sample), the app is given All files access, '
                        'and a copy an earlier install left in the files folder is deleted. Later installs keep the folder; "app" moves the RomFS back into the files folder; "sd" pushes it into <the SD card>/Android/data/<package>/files/RomFS, the app\'s own folder there (Android removes it when the app is uninstalled; the APK stays in internal storage; later installs push what changed into it and remove files that are not the pack\'s; a USB drive only when no SD card is mounted); "no-sd" moves data an earlier "sd" install put on the card back into the app files folder, else changes nothing')
    p.add_argument('--romfs-push', action='store_true', help='with --romfs-at: push the pack\'s RomFS into that folder first (an empty folder, or one of this game; nothing there is deleted)')


def _print_json(obj): print(json.dumps(obj, ensure_ascii=False, indent=2))


def cmd_doctor(a):
    from porter import toolchain
    rows = toolchain.checks(keys=a.keys)
    if a.json: _print_json([r.as_dict() for r in rows])
    else:
        for r in rows: print(f'{"ok " if r.ok else ("!! " if r.required else "-- ")} {r.name:15} {r.detail}' + (f'\n{"":19}→ {r.fix}' if r.fix and not r.ok else ''))
    return 0 if all(r.ok or not r.required for r in rows) else 1


def cmd_profiles(a):
    from porter import profiles, profiles_layer
    if a.action == 'import':
        if not a.package:
            print('porter profiles import <package.zip>', file=sys.stderr); return 2
        try:
            rec = profiles_layer.import_zip(a.package)
        except profiles_layer.LayerError as e:
            print(f'[RED] {e}', file=sys.stderr); return 2
        print(f'imported {rec["count"]} game profile(s) (r{rec["revision"]}, {str(rec["commit"])[:8]}) into {profiles_layer.layer_dir()}')
        return 0
    rows = all_entries(android_only=not a.all)
    if a.json: _print_json([r.as_dict() for r in rows]); return 0
    for r in rows: print(f'{r.id}  {r.status:12} {r.name}' + (f'  ({r.tested})' if r.tested else ''))
    return 0


def cmd_inspect(a):
    import contextlib
    from porter import pipeline
    from porter.upstream import BuildError
    try:
        with contextlib.redirect_stdout(sys.stderr if a.json else sys.stdout):
            info = phone_inspect(a.folder, a.keys)   # keep JSON stdout one document for the GUI
    except BuildError as e:
        if a.json: _print_json({'error': str(e)})
        else: print(e, file=sys.stderr)
        return 2
    if a.json: _print_json(info); return 0 if info['supported'] else 2
    print(f'{info["title_id"]}  {info.get("name", "")}\n  base: {info["base"]}')
    for u in info['updates']: print(f'  update {u["version"]}: {u["file"]}')
    for d in info['dlc']: print(f'  DLC {d["title_id"]}: {d["file"]}')
    if info.get('pack'): print(f'  packs {info["pack"]} (versions in the folder: {", ".join(info["versions"])})')
    if info['android']: print(f'  Android: {info["android"]["status"]}' + (f', tested on {info["android"]["tested"]}' if info['android']['tested'] else ''))
    if info['reason']: print(f'  {info["reason"]}')
    if info.get('experimental'): print('  porter port --experimental tries it')
    return 0 if info['supported'] else 2


def _with_progress(mode, fn):
    from porter.upstream import BuildError, PROG, nsp
    PROG.mode = nsp.progress_mode(mode)
    environ = dict(os.environ)
    try:
        fn(); return 0
    except BuildError as e:
        PROG.close(ok=False); PROG.say(f'[RED] {e}'); return 1
    except KeyboardInterrupt:
        PROG.close(ok=False); PROG.say('[RED] interrupted'); return 130
    except Exception as e:
        PROG.close(ok=False)
        if PROG.mode == 'json': PROG.say(f'[RED] {type(e).__name__}: {e}')
        raise
    finally:
        PROG.close(ok=False)
        for k in os.environ.keys() - environ.keys(): del os.environ[k]
        os.environ.update(environ)


def _resolve_config(choice, manifest=None):
    """The config folder a build compiles with, or None for main. choice: '' (the pack's recorded built_from),
    'main', or a configs/ folder name. A recorded folder that is gone is an error, not a silent fallback."""
    from porter import config_store
    root = config_store.configs_root()
    if not choice and manifest:
        recorded = manifest.get('built_from') or {}
        if recorded.get('kind') == 'config':
            choice = recorded.get('folder', '')
        else:
            return None
    if not choice or choice == 'main':
        return None
    if root is None:
        raise ValueError('No configs folder is configured (NX2A_CONFIGS).')
    folder = root / choice
    if not folder.is_dir():
        raise ValueError(f'The build config is gone: {choice}. Pick another config, or main.')
    return folder


def _staged_reexec(config_dir):
    """Re-run this very command with the engine tree staged from the config: the whole pipeline (porter.paths
    reads NX2A_NXNATIVE at import) then works from the staged copy, and the tool tree stays untouched.
    A config that patches the porter itself runs the STAGED porter: the process chdirs into the stage first,
    so `-m porter.phone_cli` resolves the package there (the tool tree's porter is never imported)."""
    import tempfile
    from porter import config_store
    from porter.runtime_update import CONFIG_APPLIED
    tool = config_store.tool_root()
    if tool is None:
        raise ValueError('No code tree is configured (NX2A_REPO).')
    staging = Path(tempfile.mkdtemp(prefix='nx2a-cfgbuild-'))
    (staging / '.owner').write_text(str(os.getpid()))   # execvpe keeps the pid: the marker names this build
    stage = config_store.stage_for_build(config_dir, tool, staging)
    env = dict(os.environ)
    env['NX2A_NXNATIVE'] = str(stage / 'nxnative')
    env['NX2A_REPO'] = str(stage)
    env.setdefault('NX2A_TOOL_TREE', str(tool))   # the real tree, for the drift check in the staged process
    env['DM_GAMES_DIR'] = str(Path(config_dir) / config_store.PROFILE_DIR)
    env['DM_GAMES_FIRST'] = '1'
    env[CONFIG_APPLIED] = Path(config_dir).name
    env['NX2A_STAGED_TREE'] = str(staging)
    if config_store.touches_porter(config_dir):
        os.chdir(stage)   # `-m` resolves porter from the cwd: the config's porter patch takes effect
    argv = [sys.executable, '-m', 'porter.phone_cli'] + sys.argv[1:]
    os.execvpe(sys.executable, argv, env)   # the staged process cleans NX2A_STAGED_TREE up at exit


def _pid_alive(pid: int) -> bool:
    try:
        os.kill(pid, 0)
        return True
    except ProcessLookupError:
        return False
    except PermissionError:
        return True   # the pid exists, owned by someone else
    except OSError:
        return False


def _clean_staged_tree():
    """The re-exec'd process removes the staged build tree it was started with, and sweeps the stale
    staging dirs of killed runs. A sibling is stale only when its owner is DEAD (the .owner marker's
    pid, written before the exec) or ancient with no marker - two builds can overlap (a rebuild beside
    a port), and an unconditional sweep would kill the other one's live tree (2A.5).
    NX2A_STAGED_TREE stays in the environment: cmd_port's re-exec guard reads it - popping it here
    would re-exec forever, one staged tree per round (the 2026-12-01 loop on the phone)."""
    import atexit
    import shutil
    staged = os.environ.get('NX2A_STAGED_TREE', '')
    if staged:
        atexit.register(shutil.rmtree, staged, True)
        for stale in Path(staged).parent.glob('nx2a-cfgbuild-*'):
            if str(stale) == staged:
                continue
            try:
                pid = int((stale / '.owner').read_text().strip())
            except (ValueError, OSError):
                pid = 0   # no readable marker: a tree from before the marker, or half-written
            if pid and _pid_alive(pid):
                continue   # a live build's tree: not ours to sweep
            if not pid and time.time() - stale.stat().st_mtime < 2 * 3600:
                continue   # marker-less but fresh: leave it, the next sweep gets it
            shutil.rmtree(stale, ignore_errors=True)


def cmd_port(a):
    from porter import pipeline
    offset = a.vercode_offset
    if offset is None:
        env = os.environ.get('NX2A_VERCODE_OFFSET', '').strip() or '0'
        try: offset = int(env)
        except ValueError: print(f'NX2A_VERCODE_OFFSET is not a number: {env}', file=sys.stderr); return 2
    if getattr(a, 'config', '') and not os.environ.get('NX2A_STAGED_TREE'):
        try:
            folder = _resolve_config(a.config)
            if folder is not None: _staged_reexec(folder)
        except ValueError as e:
            print(f'[RED] {e}', file=sys.stderr); return 2
    if (a.romfs_at is not None or a.romfs_push) and not a.install: print('--romfs-at and --romfs-push are install options: add --install, or run porter install after the port', file=sys.stderr); return 2
    from porter import install
    from porter.upstream import BuildError
    try: install.romfs_target(a.romfs_at)   # a folder the app cannot read fails now, not after the shaders
    except BuildError as e: print(e, file=sys.stderr); return 2
    opts = Options.from_args(a, vercode_offset=offset)   # every other field from the argument of its name
    return _with_progress(a.progress, lambda: pipeline.emit_result(PhonePort(opts).run()))


def cmd_c3_kill(a):
    from porter import game_mods
    line = game_mods.set_silent_kill(a.game, a.romfs, a.dist, a.angle); print(line, flush=True)
    return 1 if line.startswith('[RED]') else 0


def cmd_rebuild_runtime(a):
    from porter import config_store
    from porter.runtime_update import CONFIG_APPLIED, rebuild
    def emit(message):
        if a.progress == 'json': print(json.dumps({'ev': 'say', 'msg': message}), flush=True)
        else: print(message, flush=True)
    try:
        manifest = json.loads((Path(a.pack) / 'nx2a-data.json').read_text(encoding='utf-8'))
        config_dir = _resolve_config(a.config, manifest)
        prestaged = bool(os.environ.get('NX2A_STAGED_TREE'))
        if config_dir is not None and not prestaged and config_store.touches_porter(config_dir):
            # the config patches the porter: the rebuild must run the staged porter too, so it goes
            # through the same re-exec as a port (never returns)
            _staged_reexec(config_dir)
        if config_dir is not None:
            os.environ[CONFIG_APPLIED] = config_dir.name
            recorded = (manifest.get('built_from') or {}).get('digest', '')
            if recorded and recorded != config_store.config_digest(config_dir):
                emit('the config changed since this pack was built: rebuilding with its current content')
            tool = config_store.tool_root()
            if prestaged:
                # the re-exec replaced NX2A_REPO with the stage: the real tree rides in NX2A_TOOL_TREE,
                # so the drift hint works here too (a porter-patching config re-execs before the check below)
                given = os.environ.get('NX2A_TOOL_TREE', '').strip()
                tool = Path(given) if given else None
            if tool is not None:
                moved = config_store.drift(config_dir, tool)
                if moved:
                    emit(f'[RED] the code update touched files this config patches ({", ".join(moved)}): '
                         'the config may no longer fit - consider fixing the game again')
                gone = config_store.drift_deleted(config_dir, tool)
                if gone:
                    # the overlay would lay these files back into a tree that deleted them on purpose:
                    # a zombie revival, not a build - refuse (rebuild with main, or fix the game again)
                    emit(f'[RED] the new code deleted files this config brings back ({", ".join(gone)}): '
                         'rebuilding with it would revive them - refused. Rebuild with main, or fix the game again')
                    raise SystemExit(2)
        if a.progress == 'json': print(json.dumps({'ev': 'stage', 'k': 1, 'n': 1, 'name': 'Update runtime'}), flush=True)
        result = rebuild(a.pack, jobs=a.jobs, emit=emit, config_dir=config_dir, prestaged=prestaged)
        if a.progress == 'json': print(json.dumps({'ev': 'result', **result}), flush=True)
        else: emit('Runtime updated: ' + result['data'])
        return 0
    except KeyboardInterrupt:
        emit('[RED] Runtime update cancelled. Check the game status before retrying.'); return 130
    except Exception as error:
        emit(f'[RED] {error}'); return 1


def cmd_install(a):
    from porter import config, datapack, install, toolchain
    from porter.upstream import BuildError, PROG
    def go():
        data = Path(a.data).resolve()
        apk = Path(a.apk) if a.apk else data.with_name(data.name.removesuffix('-data') + '.apk')
        PROG.plan(1)
        cfg = config.load()
        install.install(apk, data, toolchain.find_adb(cfg), a.device or cfg.get('device'), replace_signer=a.replace_signer, romfs_at=a.romfs_at, romfs_push=a.romfs_push)
    return _with_progress(a.progress, go)


def cmd_devices(a):
    from porter import config, toolchain
    from porter.adb import Adb, AdbError
    exe = toolchain.find_adb()
    if not exe: print('adb not found', file=sys.stderr); return 1
    try: rows = Adb(exe).devices()
    except AdbError as e: print(e, file=sys.stderr); return 1
    if a.json: _print_json([{'serial': s, 'state': st, 'info': d} for s, st, d in rows]); return 0
    for s, st, d in rows: print(f'{s}\t{st}\t{d}')
    if not rows: print('no device')
    return 0


def cmd_tools(a):
    from porter import fetch
    from porter.upstream import BuildError
    names = [{'ndk': 'Android NDK', 'dotnet': '.NET SDK', 'adb': 'adb'}[n.strip()] for n in a.only.split(',') if n.strip()] or None
    if a.download:
        def go():
            items = fetch.plan(names)
            if not items: fetch.PROG.say('nothing to download: every tool is there'); return
            for it in items: fetch.PROG.say(f'{it.name} {it.version} ({it.size / 2**20:,.0f} MB) from {it.url}, license: {it.license}')
            fetch.download(items)
        return _with_progress(a.progress, go)
    try: items = fetch.plan(names)
    except (BuildError, OSError) as e: print(f'cannot read the download lists: {e}', file=sys.stderr); return 1
    if a.json: _print_json([it.as_dict() for it in items]); return 0
    for it in items: print(f'{it.name:12} {it.version:16} {it.size / 2**20:8,.0f} MB  {it.url}\n{"":12} license: {it.license}')
    print('porter tools --download fetches them' if items else 'nothing to download: every tool is there')
    return 0


def cmd_config(a):
    from porter import config
    if a.key is None:
        for k, v in config.load().items(): print(f'{k:9} {v or "-":40}  {config.KEYS[k]}')
        print(f'({config.path()})'); return 0
    if a.value is None: print(config.load().get(a.key, '')); return 0
    try: config.set_value(a.key, a.value)
    except KeyError as e: print(e.args[0], file=sys.stderr); return 1
    return 0


def cmd_saves(a):
    import contextlib
    from porter import config, saves, toolchain
    from porter.upstream import BuildError
    try:
        with contextlib.redirect_stdout(sys.stderr if a.json else sys.stdout):   # with --json, stdout is the one JSON document (the GUI parses it whole)
            cfg = config.load(); adb = saves.connect(toolchain.find_adb(cfg), a.device or cfg.get('device'))
            if a.saves_cmd == 'apps': out = saves.apps(adb)
            else:
                pkg = saves.pick_app(adb, a.package)
                if a.saves_cmd == 'list': out = saves.listing(adb, pkg)
                elif a.saves_cmd == 'export': out = {'package': pkg, 'folder': str(saves.export(adb, pkg, Path(a.dest), a.name))}
                else: out = dict(saves.import_(adb, pkg, Path(a.src), a.name), package=pkg)
    except BuildError as e:
        if a.json: _print_json({'error': str(e)})
        else: print(e, file=sys.stderr)
        return 1
    if a.json: _print_json(out)
    elif a.saves_cmd == 'apps': print('\n'.join(out) or 'no ported game is installed')
    elif a.saves_cmd == 'list':
        import time
        for r in out: print(f'{time.strftime("%Y-%m-%d %H:%M", time.localtime(r["time"]))}  {r["name"]:32} {r["files"]:5} files {r["bytes"] / 2**20:9.2f} MB' + ('  (+ device save)' if r['device'] else ''))
        if not out: print(f'no save folders on the device ({saves.saves_folder(pkg)})')
    return 0


def cmd_driver(a):   # porter driver and porter host: the installed APK rebuilt without the game files
    import contextlib
    from porter import config, driver, host, paths, saves, toolchain
    from porter.upstream import BuildError
    try:
        with contextlib.redirect_stdout(sys.stderr if a.json else sys.stdout):   # with --json, stdout is the one JSON document
            cfg = config.load(); adb = saves.connect(toolchain.find_adb(cfg), a.device or cfg.get('device'))
            lock = adb.hold(paths.user_dir())   # they reinstall the APK: not while porter install runs on the device
            try:
                out = driver.swap(adb, saves.pick_app(adb, a.package), None if a.system else a.library) if a.cmd == 'driver' else \
                      host.update(adb, saves.pick_app(adb, a.package), a.jobs)
            finally:
                if lock: lock.close()
    except BuildError as e:
        if a.json: _print_json({'error': str(e)})
        else: print(e, file=sys.stderr)
        return 1
    if a.json: _print_json(out)
    return 0


def cmd_export_apk(a):
    from porter.export_apk import export
    def emit(message):
        if a.progress == 'json': print(json.dumps({'ev': 'say', 'msg': message}), flush=True)
        else: print(message, flush=True)
    def stage(k, n, name):
        if a.progress == 'json': print(json.dumps({'ev': 'stage', 'k': k, 'n': n, 'name': name}), flush=True)
    try:
        stage(1, 2, 'Build the host')
        result = export(Path(a.data), Path(a.out), Path(a.key),
                        driver=Path(a.driver) if a.driver else None,
                        vercode_offset=a.vercode_offset, package=a.package or None,
                        version_name=a.version_name or None, jobs=a.jobs, emit=emit)
        stage(2, 2, 'Pack the APK')
        if a.progress == 'json': print(json.dumps({'ev': 'result', **result}), flush=True)
        else: emit('APK: ' + result['apk'])
        return 0
    except KeyboardInterrupt:
        emit('[RED] The export was cancelled. Nothing was installed.'); return 130
    except Exception as error:
        emit(f'[RED] {error}'); return 1


def main(argv):
    if hasattr(sys.stdout, 'reconfigure'): sys.stdout.reconfigure(encoding='utf-8', errors='replace')   # game names and progress bars on a Windows console
    _clean_staged_tree()
    a = _parser().parse_args(argv)
    return {'doctor': cmd_doctor, 'profiles': cmd_profiles, 'inspect': cmd_inspect, 'port': cmd_port, 'rebuild-runtime': cmd_rebuild_runtime, 'c3-kill': cmd_c3_kill, 'install': cmd_install, 'devices': cmd_devices, 'tools': cmd_tools, 'config': cmd_config, 'saves': cmd_saves, 'driver': cmd_driver, 'host': cmd_driver, 'export-apk': cmd_export_apk}[a.cmd](a)


if __name__ == "__main__": sys.exit(main(sys.argv[1:]))
