#!/usr/bin/env python3
"""Decompile and recompile the maps of a custom .pk3 (one made by a mapper) for testing.

usage: ./decompile_and_test.py <custom.pk3> [options]          (Linux)
       py decompile_and_test.py <custom.pk3> [options]         (Windows)

  --suffix S     appended to each map name (default 1): mp_custom -> mp_custom1
  --portals      rebuild the cell portals (map_portals = 1); a map that gets dropped
                 portals or fails is compiled again without them. Without this option the
                 map is one cell (portals only speed up drawing in the game); one with too
                 many surfaces for one cell (MAX_WINDINGS_PER_CELL) is compiled again with
                 portals
  --full-vis     full vis instead of vis -fast (slower, better culling)
  --no-light     skip flare (faster; the map has no lightmaps)
  --samplesize N lightmap sample size for q3map (default 16; 32 is tried if the lightmaps
                 do not fit)
  --timeout M    minutes q3map may take for the vis step (default 60)
  --bsp-timeout M  minutes q3map may take for one bsp attempt (default 6: real compiles take
                 seconds to about 5 minutes; a longer one is q3map hung in its triangulation
                 bug, and the terrain is repaired and the map compiled again). A map whose
                 compile hangs MAX_HANGS (3) times is given up.
  --no-limits    for tricky maps: no bsp time limit of its own (the bsp step gets --timeout
                 too) and no limit on hangs
  --always-grid  q3map bsp with the 1024 unit block grid from the start (by default -blocksize 0
                 first and the grid as a retry; see compile_map)
  --stock        compile as a mapper would: q3map with its defaults (the block grid), once; no
                 repairs, no retries, no stray entities kept out. What the decompiler does alone.
  --decompiler P another bsp_decompiler build than bin/bsp_decompiler (for comparisons)
  --with P.pk3   another .pk3 the map takes textures, shaders or models from (e.g. a texture
                 pack); can be given more than once. Used for compiling only, not packed.
  --game FOLDER  the installed game (e.g. "C:\\Program Files (x86)\\Call of Duty"): its main
                 and uo folders are read instead of paks/ and paks/uo/

For each BSP in the .pk3 (maps/*.bsp, maps/mp/*.bsp) it:
  1. decompiles it with bin/bsp_decompiler (texture sizes from paks/, paks/uo/ and the custom pk3)
  2. compiles the .map with the UO mod tools under wine: q3map (bsp), q3map -vis, flare
     (if q3map fails with "triangulation failed", terrain patches at the reported polygon made
     only of triangles thinner than 0.3 units - invisible strips - are removed, and it retries)
     If the bsp step still fails, the map is decompiled and compiled again: with exact plane
     points (exact_plane_points = 1) after the triangulation bug, then with brush faces moved
     off the sky (separate_touching_faces = 1, off by default), then without the decompiler
     fixes, then with cell portals after MAX_WINDINGS_PER_CELL.
  3. writes custom_test/output/<pk3 name><suffix>.pk3 with every file of the original .pk3,
     unchanged and in the same folders, plus the recompiled map under its new name and the
     files the game finds by map name, copied to the new name: the map script (calls into
     itself renamed), levelshot, .sun, .eal, sound aliases and load specs (.csv), and an
     .arena entry.
     The original map stays in it, so both can be loaded and compared:
     /devmap <name> and /devmap <name><suffix>.

Needs: the decompiler (Linux: bin/bsp_decompiler, from make; Windows: bin/BSP Decompiler.exe),
Python 3.8 or later, the game's .pk3 files in paks/ (main) and paks/uo/ (United Offensive,
including the localized_english paks) or the game folder given with --game, and the mod tools
in custom_test/Call of Duty/uotools/bin (q3map.exe, flare.exe, flare.cfg, msvc*.dll) and
custom_test/Call of Duty/uo/shadertypes.
Linux: the tools run under wine; a wine prefix is made in custom_test/wineprefix on first use.
Windows: the tools run directly. The game folder for them gets hard links to the game's .pk3
files (copies when the game is on another drive; made once) and junctions for folders, so no
administrator rights are needed.

Work files (decompiled .map, compile logs) are in custom_test/<pk3 name>/; the compiler's
game folder is "custom_test/Call of Duty" (under wine drive K: is custom_test;
custom_test/game is a link to it for flare).
"""
import argparse
import glob
import math
import os
import re
import shutil
import struct
import subprocess
import sys
import zipfile
import zlib

WINDOWS = os.name == 'nt'  # Windows: the tools run directly; elsewhere under wine
REPO = os.path.dirname(os.path.abspath(__file__))
WORK = os.path.join(REPO, 'custom_test')
GAME = os.path.join(WORK, 'Call of Duty')  # q3map wants 'Call of Duty' in the path
GAME_LINK = os.path.join(WORK, 'game')  # flare wants 'game' in the path: a link to it
TOOLS = os.path.join(GAME, 'uotools', 'bin')
PREFIX = os.path.join(WORK, 'wineprefix')
PAKS = os.path.join(REPO, 'paks')  # the game's main .pk3 files ...
PAKS_UO = os.path.join(PAKS, 'uo')  # ... and United Offensive's (see use_game_folder)
DECOMPILER = os.path.join(REPO, 'bin', 'BSP Decompiler.exe' if WINDOWS else 'bsp_decompiler')
DECOMPILER_COPY = 'bsp_decompiler.exe' if WINDOWS else 'bsp_decompiler'  # its name in a decompile folder
# the game folder as the tools see it: wine's drive K: is custom_test
DOS_GAME = GAME if WINDOWS else 'K:\\Call of Duty'
DOS_FLARE_GAME = GAME_LINK if WINDOWS else 'K:\\game'


def use_game_folder(folder):
    """the game's .pk3 files from an installed game (its main and uo folders) instead of paks/"""
    global PAKS, PAKS_UO
    PAKS, PAKS_UO = os.path.join(folder, 'main'), os.path.join(folder, 'uo')
    if not os.path.isdir(PAKS):
        fail('%s is not a Call of Duty folder (it has no main folder)' % folder)


# ---- links: symlinks; on Windows (where those need administrator rights) junctions for
# folders and hard links for files, or copies across drives ----

def make_link(target, link):
    """link -> target (a relative target is relative to the link's folder)"""
    if not WINDOWS:
        os.symlink(target, link)
        return
    target = os.path.normpath(os.path.join(os.path.dirname(os.path.abspath(link)), target))
    if os.path.isdir(target):
        subprocess.run(['cmd', '/c', 'mklink', '/J', link, target], check=True, stdout=subprocess.DEVNULL, stderr=subprocess.DEVNULL)
    else:
        try:
            os.link(target, link)
        except OSError:
            shutil.copy2(target, link)


def is_link(path):
    """a link made by make_link (on Windows: a junction; files are hard links, see sync_pk3s)"""
    return os.path.islink(path) or (WINDOWS and getattr(os.path, 'isjunction', lambda p: False)(path))


def remove_link(path):
    if WINDOWS and os.path.isdir(path):
        os.rmdir(path)  # a junction: removes the link, not the folder it points to
    else:
        os.remove(path)


def sync_pk3s(folder, source):
    """folder gets a link to each .pk3 of source, and no other .pk3 (POSIX: those links; Windows:
    hard links or copies, kept while the same size as the game's file)"""
    wanted = {os.path.basename(p): p for p in glob.glob(os.path.join(source, '*.pk3'))}
    for name in os.listdir(folder):
        path = os.path.join(folder, name)
        if not name.lower().endswith('.pk3'):
            continue
        if WINDOWS:
            if os.path.isfile(path) and (name not in wanted or os.path.getsize(path) != os.path.getsize(wanted[name])):
                os.remove(path)
        elif os.path.islink(path):
            os.remove(path)
    for name, pk3 in sorted(wanted.items()):
        if not os.path.lexists(os.path.join(folder, name)):
            make_link(pk3, os.path.join(folder, name))
ITEMS = WORK  # work folders of the pk3s: <ITEMS>/<pk3 name>


def use_job_folder(index):
    """for running several tests at once (decompile_and_test_batch.py --jobs): this process gets
    its own compiler game folder and work folders in custom_test/jobs/<index>; the tools,
    shadertypes and wine prefix are shared"""
    global GAME, GAME_LINK, DOS_GAME, DOS_FLARE_GAME, ITEMS
    shared = os.path.join(WORK, 'Call of Duty')
    root = os.path.join(WORK, 'jobs', str(index))
    GAME = os.path.join(root, 'Call of Duty')
    GAME_LINK = os.path.join(root, 'game')
    DOS_GAME = GAME if WINDOWS else 'K:\\jobs\\%d\\Call of Duty' % index
    DOS_FLARE_GAME = GAME_LINK if WINDOWS else 'K:\\jobs\\%d\\game' % index
    ITEMS = os.path.join(root, 'work')
    os.makedirs(os.path.join(GAME, 'uo'), exist_ok=True)
    os.makedirs(os.path.join(GAME, 'main'), exist_ok=True)
    os.makedirs(ITEMS, exist_ok=True)
    for link, target in ((os.path.join(GAME, 'uotools'), os.path.join(shared, 'uotools')),
                         (os.path.join(GAME, 'uo', 'shadertypes'), os.path.join(shared, 'uo', 'shadertypes'))):
        if not os.path.lexists(link):
            make_link(target, link)
LINK_PREFIX = 'zzz_test_'  # the custom pk3 in the compiler's uo folder: read last, wins


class TestError(Exception):
    """a step failed; stage is 'setup', 'archive', 'decompile' or 'compile'"""
    def __init__(self, message, stage='setup', logs=None):
        Exception.__init__(self, message)
        self.stage = stage
        self.logs = logs


def fail(message, stage='setup', logs=None):
    raise TestError(message, stage, logs)


def wine_env():
    env = dict(os.environ)
    env['WINEPREFIX'] = PREFIX
    env['WINEDEBUG'] = '-all'
    return env


RENAMED_TYPES = ('.gsc', '.csv', '.sun', '.eal', '.dds', '.jpg', '.tga')  # found by map name


def setup(custom_pk3, extra_pk3s, wine=True):
    for need in ('q3map.exe', 'flare.exe'):
        if not os.path.isfile(os.path.join(TOOLS, need)):
            fail('%s is missing: copy the UO mod tools (q3map.exe, flare.exe, flare.cfg, msvc*.dll) there' % os.path.join(TOOLS, need))
    if not os.path.isdir(os.path.join(GAME, 'uo', 'shadertypes')):
        fail('%s is missing (the shadertypes folder of the UO mod tools)' % os.path.join(GAME, 'uo', 'shadertypes'))
    if not os.path.isfile(DECOMPILER):
        fail('%s is missing: %s' % (DECOMPILER, 'it comes with the release' if WINDOWS else 'run make first'))
    if not glob.glob(os.path.join(PAKS, '*.pk3')):
        fail('no .pk3 files in %s (copy the game\'s there, or give the game folder with --game)' % PAKS)
    if not WINDOWS and not shutil.which('wine'):
        fail('wine is not installed')

    # the compiler's game folder: links to the game's pk3 files, and the custom pk3 last
    for sub, source in (('main', PAKS), ('uo', PAKS_UO)):
        folder = os.path.join(GAME, sub)
        os.makedirs(folder, exist_ok=True)
        sync_pk3s(folder, source)
    os.makedirs(os.path.join(GAME, 'uo', 'scripts'), exist_ok=True)
    cfg = os.path.join(GAME, 'main', 'default.cfg')
    if not os.path.exists(cfg):
        open(cfg, 'w').write('// placeholder config for the light compiler\n')
    make_link(os.path.abspath(custom_pk3), os.path.join(GAME, 'uo', LINK_PREFIX + os.path.basename(custom_pk3)))
    for i, extra in enumerate(extra_pk3s):
        # read before the custom pk3, after the game's
        make_link(os.path.abspath(extra), os.path.join(GAME, 'uo', 'zzy_with%02d_%s' % (i, os.path.basename(extra))))
    if not os.path.lexists(GAME_LINK):
        make_link('Call of Duty', GAME_LINK)

    if wine and not WINDOWS:
        prepare_wine()


SHARED_SHADERTYPES = os.path.join(WORK, 'Call of Duty', 'uo', 'shadertypes')
ADDED_SHADERTYPES = os.path.join(SHARED_SHADERTYPES, 'added_by_test.txt')  # what install_shadertypes put into the shared folder


def install_shadertypes(original):
    """q3map reads shader types only from uo/shadertypes/world/<type>.stype on disk (the type is
    the part of a material name before '@': mp_market/nonsolid@flags is world/nonsolid), never
    from the pk3. Custom maps ship their own types in the pk3's shadertypes folder, sometimes in
    another category than world (mp_market: model/nonsolid.stype; its map needs
    world/nonsolid). Each .stype of the extracted pk3 (original) whose name the tools' world
    folder lacks is installed as world/<name>.stype, a world/ one in the pk3 first. Stock types
    are never replaced. With a job folder the job gets its own world folder (links to the stock
    files plus these); without one they go into the shared folder and are removed again by the
    next call. Returns the names installed."""
    target = os.path.join(GAME, 'uo', 'shadertypes')
    shared_world = os.path.join(SHARED_SHADERTYPES, 'world')
    if os.path.isfile(ADDED_SHADERTYPES):
        # left by the last test without a job folder (also one that was interrupted)
        for name in open(ADDED_SHADERTYPES).read().split():
            path = os.path.join(shared_world, os.path.basename(name))
            if os.path.isfile(path):
                os.remove(path)
        os.remove(ADDED_SHADERTYPES)
    private = os.path.abspath(target) != os.path.abspath(SHARED_SHADERTYPES)  # a job folder's (a link)
    if private and not is_link(target):
        shutil.rmtree(target)  # the last test's own folder
        make_link(SHARED_SHADERTYPES, target)

    stock = {n.lower() for n in os.listdir(shared_world)} if os.path.isdir(shared_world) else set()
    found = {}  # name.stype (lower case): path, world/ first
    for root, dirs, files in os.walk(original):
        parts = os.path.relpath(root, original).replace(os.sep, '/').lower().split('/')
        if parts[0] != 'shadertypes':
            continue
        for name in files:
            key = name.lower()
            if not key.endswith('.stype') or key in stock:
                continue
            if key not in found or parts[1:] == ['world']:
                found[key] = os.path.join(root, name)
    if not found:
        return []
    if private:
        # a world folder of this job's own: links to the stock types plus the pk3's
        remove_link(target)
        world = os.path.join(target, 'world')
        os.makedirs(world)
        for category in os.listdir(SHARED_SHADERTYPES):
            if category != 'world':
                make_link(os.path.join(SHARED_SHADERTYPES, category), os.path.join(target, category))
        for name in os.listdir(shared_world):
            make_link(os.path.join(shared_world, name), os.path.join(world, name))
    else:
        world = shared_world
    for key, path in sorted(found.items()):
        destination = os.path.join(world, key)
        if not private:
            with open(ADDED_SHADERTYPES, 'a') as out:
                out.write(key + '\n')
        shutil.copyfile(path, destination)
    return sorted(os.path.splitext(k)[0] for k in found)


def prepare_wine():
    if WINDOWS:
        return  # the tools run directly
    # wine prefix with drive K: on custom_test (the light compiler wants a "game" folder in the path)
    if not os.path.isdir(os.path.join(PREFIX, 'dosdevices')):
        print('making the wine prefix (first run only)...')
        subprocess.run(['wineboot', '-i'], env=wine_env(), stdout=subprocess.DEVNULL, stderr=subprocess.DEVNULL)
        subprocess.run(['wineserver', '-w'], env=wine_env())
    # no crash dialog when a tool crashes (q3map does, in the triangulation); the crash report
    # still goes to the tool's log, where it is detected
    subprocess.run(['wine', 'reg', 'add', 'HKCU\\Software\\Wine\\WineDbg', '/v', 'ShowCrashDialog', '/t', 'REG_DWORD', '/d', '0', '/f'],
                   env=wine_env(), stdout=subprocess.DEVNULL, stderr=subprocess.DEVNULL)
    k = os.path.join(PREFIX, 'dosdevices', 'k:')
    if os.path.lexists(k):
        os.remove(k)
    os.symlink(WORK, k)


def kill_processes(text):
    """kills the processes whose command line contains text (a timed out tool of this job;
    wineserver -k would stop the other jobs' tools too)"""
    if WINDOWS:
        script = ('Get-CimInstance Win32_Process | Where-Object { $_.ProcessId -ne %d -and $_.CommandLine -and '
                  '$_.CommandLine.Contains($env:KILL_TEXT) } | ForEach-Object { Stop-Process -Id $_.ProcessId -Force '
                  '-ErrorAction SilentlyContinue }' % os.getpid())
        subprocess.run(['powershell', '-NoProfile', '-NonInteractive', '-Command', script], env=dict(os.environ, KILL_TEXT=text),
                       stdout=subprocess.DEVNULL, stderr=subprocess.DEVNULL)
        return
    for pid in os.listdir('/proc'):
        if not pid.isdigit() or int(pid) == os.getpid():
            continue
        try:
            cmdline = open('/proc/%s/cmdline' % pid, 'rb').read().replace(b'\0', b' ').decode('utf-8', 'replace')
        except OSError:
            continue
        if text in cmdline:
            try:
                os.kill(int(pid), 9)
            except OSError:
                pass


def run_tool(exe, args, log, timeout, workdir=None):
    workdir = workdir or DOS_GAME + '\\uotools\\bin'
    if WINDOWS:
        with open(log, 'w') as out:
            try:
                code = subprocess.run([os.path.join(DOS_GAME, 'uotools', 'bin', exe)] + args, cwd=workdir, stdout=out, stderr=subprocess.STDOUT,
                                      timeout=timeout).returncode  # killed by subprocess on the timeout
            except subprocess.TimeoutExpired:
                out.write('\nTIMEOUT after %d s\n' % timeout)
                return -1
            if code & 0xffffffff >= 0xc0000000:
                # a crash (the triangulation's): an exception code, said in the log like wine does (q3map_reason)
                out.write('\nUnhandled exception: code %08x\n' % (code & 0xffffffff))
            return code
    command = ['wine', 'start', '/wait', '/b', '/d', workdir, DOS_GAME + '\\uotools\\bin\\' + exe] + args
    with open(log, 'w') as out:
        try:
            result = subprocess.run(command, cwd=TOOLS, env=wine_env(), stdout=out, stderr=subprocess.STDOUT, timeout=timeout)
            return result.returncode
        except subprocess.TimeoutExpired:
            kill_processes(args[-1])  # the map path: unique to this job and map
            out.write('\nTIMEOUT after %d s\n' % timeout)
            return -1


if WINDOWS:
    # no "has stopped working" dialog when a tool crashes (q3map does, in the triangulation): it would
    # wait for a click until the timeout. The tools inherit this process's error mode.
    import ctypes
    ctypes.windll.kernel32.SetErrorMode(0x0001 | 0x0002 | 0x8000)  # FAILCRITICALERRORS, NOGPFAULTERRORBOX, NOOPENFILEERRORBOX


# decompiler settings of fixes that change the output of every map; a map that fails with them is
# tried once without, so a fix can never make the pipeline worse than before it
DECOMPILER_MEMORY = 4 << 30  # bytes; a decompile that needs more fails that map instead of the machine


def limit_decompiler_memory():
    import resource
    resource.setrlimit(resource.RLIMIT_AS, (DECOMPILER_MEMORY, DECOMPILER_MEMORY))


DECOMPILER_FIXES = ('snap_terrain', 'weld_terrain', 'caulk_hidden_faces', 'drop_sliver_faces', 'terrain_from_collision', 'approximate_curves',
                    'drop_sliver_patches', 'drop_thin_strips', 'lift_flat_curves', 'face_sample_sizes')


# bsp failures a decompile with exact plane points may get past (the triangulation bug, its hangs)
EXACT_POINTS_RETRY = re.compile(r'^(?!vis:).*(triangulation failed|Problem face|Degenerate triangle|TIMEOUT)')


def decompile(bsp, folder, portals, fixes=True, exact_points=False, strays=True, sky_faces=False):
    """bsp -> .map with bin/bsp_decompiler; returns the .map path"""
    os.makedirs(folder, exist_ok=True)
    shutil.copy(DECOMPILER, os.path.join(folder, DECOMPILER_COPY))
    settings = open(os.path.join(REPO, 'bin', 'settings.lua')).read()
    settings = re.sub(r'^pause\s*=\s*\d+', 'pause = 0', settings, flags=re.M)
    settings = re.sub(r'^game_path\s*=\s*"[^"]*"', 'game_path = "%s"' % os.path.join(GAME, 'main'), settings, flags=re.M)
    settings = re.sub(r'^map_portals\s*=\s*\d+', 'map_portals = %d' % (1 if portals else 0), settings, flags=re.M)
    for fix in DECOMPILER_FIXES:
        settings = re.sub(r'^%s\s*=\s*\d+' % fix, '%s = %d' % (fix, 1 if fixes else 0), settings, flags=re.M)
    settings = re.sub(r'^exact_plane_points\s*=\s*\d+', 'exact_plane_points = %d' % (1 if exact_points else 0), settings, flags=re.M)
    if sky_faces:  # off by default in the decompiler (it breaks about twice the maps it fixes): a retry
        settings = re.sub(r'^separate_touching_faces\s*=\s*\d+', 'separate_touching_faces = 1', settings, flags=re.M)
    open(os.path.join(folder, 'settings.lua'), 'w').write(settings)
    name = os.path.splitext(os.path.basename(bsp))[0]
    data = os.path.join(folder, 'data', name + '.map')
    for old in glob.glob(os.path.join(folder, 'data', '*.map')):
        os.remove(old)
    log = os.path.join(folder, 'decompile.log')
    with open(log, 'w') as out:
        try:
            # no memory limit on Windows (preexec_fn is POSIX only)
            code = subprocess.run([os.path.join(folder, DECOMPILER_COPY), os.path.abspath(bsp)], cwd=folder, stdout=out, stderr=subprocess.STDOUT,
                                  timeout=1800, **({} if WINDOWS else {'preexec_fn': limit_decompiler_memory})).returncode
        except subprocess.TimeoutExpired:
            code = 'timeout after 1800 s'
    written = glob.glob(os.path.join(folder, 'data', '*.map'))
    if not os.path.exists(data) and len(written) == 1:
        data = written[0]  # the decompiler ends the name at its first dot (map_v1.1.bsp: map_v1.map)
    if not os.path.exists(data):
        text = open(log, errors='replace').read().replace('\r', '\n')
        last = [l.strip() for l in text.split('\n') if l.strip() and '%' not in l][-1:]
        fail('decompiler failed (exit %s): %s' % (code, last[0] if last else 'no output'), 'decompile', folder)
    if strays:
        collect_stray_entities(data)
    elif os.path.exists(data + '.strays'):
        os.remove(data + '.strays')
    return data


def read_lumps(data):
    """CoD1 bsp bytes -> [(offset, length)] of its 33 lumps"""
    return [struct.unpack_from('<II', data, 8 + 8 * i)[::-1] for i in range(33)]


STRAY = re.compile(r'// entity outside the map[^\n]*\n// \{\n((?:// "[^"\n]*" "[^"\n]*"\n)*)// \}\n')


def collect_stray_entities(map_path):
    """The decompiler writes the point entities outside the original's sealed space (added to the
    bsp after it was compiled: q3map would find the map leaking from them) as comments
    (comment_stray_entities). Copies them to <map>.strays, for compile_map to put them into the
    compiled bsp, so the test pk3 keeps all the original's entities. Returns how many."""
    strays_path = map_path + '.strays'
    if os.path.exists(strays_path):
        os.remove(strays_path)
    blocks = ['{\n' + re.sub(r'(?m)^// ', '', m.group(1)) + '}\n' for m in STRAY.finditer(open(map_path, encoding='latin-1').read())]
    if blocks:
        open(strays_path, 'w', encoding='latin-1').write(''.join(blocks))
    return len(blocks)


def insert_entities(bsp, entities):
    """appends entity blocks to the entity lump (29) of a compiled CoD1 bsp; the lumps keep their
    order in the file, the ones after it move"""
    data = open(bsp, 'rb').read()
    lumps = read_lumps(data)
    offset, length = lumps[29]
    text = data[offset:offset + length].rstrip(b'\0')
    if text and not text.endswith(b'\n'):
        text += b'\n'
    new_entities = text + entities.encode('latin-1') + b'\0'
    header = bytearray(data[:8 + 8 * 33])
    body = bytearray()
    start = len(header)
    for i in sorted(range(33), key=lambda i: (lumps[i][0], i)):
        chunk = new_entities if i == 29 else data[lumps[i][0]:lumps[i][0] + lumps[i][1]]
        while (start + len(body)) % 4:
            body += b'\0'
        struct.pack_into('<II', header, 8 + 8 * i, len(chunk), start + len(body))
        body += chunk
    open(bsp, 'wb').write(bytes(header) + bytes(body))


def q3map_reason(log):
    """the line of a q3map log that says why it failed"""
    if not log or not os.path.exists(log):
        return 'no log'
    lines = open(log, errors='replace').read().split('\n')
    crash = [l for l in lines if 'Unhandled' in l]
    if crash:
        where = ' in the triangulation' if '004254CC' in crash[0] else ''
        return 'q3map crashed%s: %s' % (where, crash[0].split('wine: ')[-1].strip())
    for pattern in (r'q3map hung \d+ times', r'TIMEOUT', r'problem|code bug', r'exceeded|MAX_MAP', r'aborting|ERROR|Error', r'WARNING: .*leak|leaked'):
        for i, line in enumerate(lines):
            if re.search(pattern, line):
                return line.strip() if 'problem' not in line else ' '.join(l.strip() for l in lines[max(0, i - 2):i + 1])
    tail = [l.strip() for l in lines if l.strip()]
    return 'no error message; last line: ' + (tail[-1] if tail else '(empty)')


MAX_REPAIRS = 30
BSP_TIMEOUT = 6  # minutes; real bsp steps take seconds (median 8 s, longest seen 311 s), longer is a hang
MAX_HANGS = 3  # hung bsp attempts of one compile before it is given up (no passing map needed more)
SLIVER = 0.3  # draw vertices are rounded to about 0.25 units: thinner triangles can be lines in the source
NEAR = 1.0  # a patch is at the problem polygon if one of its vertices is this close to one of its points
FAR = 8.0  # the farthest vertex lifted for a problem polygon that has none of its own
ON_TRIANGLE = 0.5  # a problem point this close to a terrain triangle is on it (fan_tips)
LIFT = 0.5  # units a terrain vertex is moved off the surface so q3map does not merge it (about)
MAX_LIFTS = 3  # times one vertex is lifted at most
SLIVER_PASSES = (SLIVER, 1.0, 2.0)  # with no problem polygon: the thin triangles lifted, by thickness
MAP_WIDE_AFTER = 5  # point repairs before a whole-map pass of SLIVER_PASSES

PATCH = re.compile(r'\n \{\n  patchTerrainDef3\n  \{\n   (\S+)\n   \( (\d+) (\d+) ([^)]*)\)\n\(\n(.*?)\n\)\n  \}\n \}(?=\n)', re.S)


def problem_points(log):
    text = open(log, errors='replace').read()
    if 'triangulation failed' not in text:
        return []
    points = []
    for block in re.findall(r'Problem face verts:\s*\n(.*)', text)[-1:]:
        points += [tuple(map(float, p.split())) for p in re.findall(r'\(([^()]*)\)', block)]
    return points


def patch_rows(body):
    """the vertex rows of a patch: lists of [x, y, z, s, t, r, g, b, a, flag] (as text)"""
    rows = []
    for line in body.split('\n'):
        if line.startswith('( ('):
            rows.append([v.split() for v in re.findall(r'\(\s*([^()]*?)\s*\)', line[1:])])
    return rows


def triangle_height(t):
    e = [[t[(k + 1) % 3][i] - t[k][i] for i in range(3)] for k in range(3)]
    cross = (e[0][1] * e[1][2] - e[0][2] * e[1][1], e[0][2] * e[1][0] - e[0][0] * e[1][2], e[0][0] * e[1][1] - e[0][1] * e[1][0])
    longest = max(sum(x * x for x in v) ** 0.5 for v in e)
    return sum(x * x for x in cross) ** 0.5 / longest if longest > 0 else 0.0


def patch_is_sliver(rows):
    """every triangle of the patch thinner than SLIVER (an invisible strip)"""
    xyz = [[tuple(float(x) for x in v[:3]) for v in row] for row in rows]
    for r in range(len(xyz) - 1):
        for c in range(min(len(xyz[r]), len(xyz[r + 1])) - 1):
            a, b, cc, d = xyz[r][c], xyz[r][c + 1], xyz[r + 1][c], xyz[r + 1][c + 1]
            if triangle_height((a, b, cc)) >= SLIVER or triangle_height((cc, b, d)) >= SLIVER:
                return False
    return True


def patch_triangles(rows):
    """the triangles of a terrain grid, as q3map makes them: two per quad"""
    for r in range(len(rows) - 1):
        for c in range(min(len(rows[r]), len(rows[r + 1])) - 1):
            a, b, cc, d = rows[r][c], rows[r][c + 1], rows[r + 1][c], rows[r + 1][c + 1]
            yield (a, b, cc)
            yield (cc, b, d)


def point_triangle_distance(p, t):
    """distance from point p to triangle t (3 points), all as float tuples"""
    def sub(u, v): return (u[0] - v[0], u[1] - v[1], u[2] - v[2])
    def dot(u, v): return u[0] * v[0] + u[1] * v[1] + u[2] * v[2]
    def cross(u, v): return (u[1] * v[2] - u[2] * v[1], u[2] * v[0] - u[0] * v[2], u[0] * v[1] - u[1] * v[0])
    def segment(a, b):
        e = sub(b, a); k = max(0.0, min(1.0, dot(sub(p, a), e) / max(dot(e, e), 1e-12)))
        q = (a[0] + k * e[0], a[1] + k * e[1], a[2] + k * e[2])
        return dot(sub(p, q), sub(p, q)) ** 0.5
    a, b, c = t
    n = cross(sub(b, a), sub(c, a)); length = dot(n, n) ** 0.5
    if length > 1e-9:
        n = (n[0] / length, n[1] / length, n[2] / length)
        d = dot(sub(p, a), n)
        q = (p[0] - d * n[0], p[1] - d * n[1], p[2] - d * n[2])
        if all(dot(cross(sub(v, u), sub(q, u)), n) >= -1e-9 for u, v in ((a, b), (b, c), (c, a))):
            return abs(d)
    return min(segment(a, b), segment(b, c), segment(c, a))


def fan_tips(patches, problem):
    """the problem polygon's points are often in the middle of long edges, far from any vertex:
    thin fans of the original compile (one tip vertex, its far side split by the corners of
    the next surface). For each terrain triangle within ON_TRIANGLE of a point, the vertex
    opposite its shortest edge (the tip of the fan). Lifting the tip puts the whole fan in a
    plane of its own, which q3map does not merge with the ground around."""
    tips = set()
    for m, rows in patches:
        xyz = [[tuple(float(x) for x in v[:3]) for v in row] for row in rows]
        lo = [min(v[i] for row in xyz for v in row) - ON_TRIANGLE for i in range(3)]
        hi = [max(v[i] for row in xyz for v in row) + ON_TRIANGLE for i in range(3)]
        points = [p for p in problem if all(lo[i] <= p[i] <= hi[i] for i in range(3))]
        if not points:
            continue
        for r in range(len(rows) - 1):
            for c in range(min(len(rows[r]), len(rows[r + 1])) - 1):
                quad = (rows[r][c], rows[r][c + 1], rows[r + 1][c], rows[r + 1][c + 1])
                # both diagonals: the turned flag decides which one q3map takes
                for t in ((0, 1, 2), (2, 1, 3), (0, 3, 2), (3, 0, 1)):
                    corners = [quad[k] for k in t]
                    pos = [tuple(float(x) for x in v[:3]) for v in corners]
                    if triangle_height(pos) <= 0.0 or not any(point_triangle_distance(p, pos) <= ON_TRIANGLE for p in points):
                        continue
                    edges = [sum((pos[(k + 2) % 3][i] - pos[(k + 1) % 3][i]) ** 2 for i in range(3)) for k in range(3)]
                    tips.add(tuple(corners[edges.index(min(edges))][:3]))
    return tips


def vertex_normals(patches):
    """the surface normal at each terrain vertex (keyed by its position text), facing up"""
    sums = {}
    for m, rows in patches:
        for tri in patch_triangles(rows):
            p = [tuple(float(x) for x in v[:3]) for v in tri]
            e1, e2 = [p[1][i] - p[0][i] for i in range(3)], [p[2][i] - p[0][i] for i in range(3)]
            n = (e1[1] * e2[2] - e1[2] * e2[1], e1[2] * e2[0] - e1[0] * e2[2], e1[0] * e2[1] - e1[1] * e2[0])
            length = math.sqrt(sum(x * x for x in n))
            if length < 1e-9:
                continue
            for v in tri:
                key = tuple(v[:3])
                s = sums.get(key, (0.0, 0.0, 0.0))
                sign = -1 if sum(a * b for a, b in zip(s, n)) < 0 else 1
                sums[key] = tuple(a + sign * b / length for a, b in zip(s, n))
    normals = {}
    for key, s in sums.items():
        length = math.sqrt(sum(x * x for x in s))
        n = tuple(x / length for x in s) if length > 1e-9 else (0.0, 0.0, 1.0)
        normals[key] = n if (n[2], n[0], n[1]) >= (0, 0, 0) else tuple(-x for x in n)
    return normals


def sliver_middles(patches, height):
    """the vertex in the middle of each terrain triangle thinner than height (the one nearly
    on its long edge)"""
    found = set()
    for m, rows in patches:
        for tri in patch_triangles(rows):
            p = [tuple(float(x) for x in v[:3]) for v in tri]
            if len(set(p)) == 3 and triangle_height(p) < height:
                sides = [math.dist(p[(i + 1) % 3], p[(i + 2) % 3]) for i in range(3)]
                found.add(tuple(tri[sides.index(max(sides))][:3]))
    return found


def lift_vertices(source, patches, keys):
    """moves the terrain vertices at keys (position texts) LIFT units along the surface, in
    every patch that has them, so the terrain stays closed. Returns the new source and the
    new position text of each."""
    normals = vertex_normals(patches)
    moved = {}
    for key in keys:
        n = normals.get(key, (0.0, 0.0, 1.0))
        # a different amount for each vertex (0.6 to 1.4 times LIFT), so the lifted vertices
        # are not on a plane of their own for q3map to merge again
        amount = LIFT * (0.6 + 0.8 * (zlib.crc32(' '.join(key).encode()) % 1000) / 999)
        moved[key] = ['%.6g' % (float(key[i]) + amount * n[i]) for i in range(3)]
    def lifted(match):
        v = match.group(1).split()
        if tuple(v[:3]) in moved:
            v[:3] = moved[tuple(v[:3])]
        return '( ' + ' '.join(v) + ' )'
    pieces, at = [], 0
    for m, rows in patches:
        if any(tuple(v[:3]) in keys for row in rows for v in row):
            lines = [re.sub(r'\(\s*([^()]*?)\s*\)', lifted, line) if line.startswith('( (') else line for line in m.group(5).split('\n')]
            pieces += [source[at:m.start(5)], '\n'.join(lines)]
            at = m.end(5)
    pieces.append(source[at:])
    return ''.join(pieces), {key: tuple(v) for key, v in moved.items()}


def q3map_crashed(log):
    return 'Unhandled' in open(log, errors='replace').read()


BRUSH = re.compile(r'// brush \d+\n\{\n(.*?)\n\}', re.S)
FACE_POINTS = re.compile(r'\( (\S+) (\S+) (\S+) \) \( (\S+) (\S+) (\S+) \) \( (\S+) (\S+) (\S+) \) (\S+)')
SKY_GAP = 0.25  # a brush face touching a face at a problem polygon is moved back this far
SKY_THIN = 16.0  # ...if the brush is at most this thick across the face
TINY_PROBLEM = 1.0  # a problem polygon at most this large: a gap or overlap where two brushes' faces meet


def repair_sky_contact(source, problem, skip=frozenset()):
    """A brush touching a face makes a hole in it; a long thin hole (the end of an 8 unit slab,
    plank or wall against the sky box or a large wall) gives q3map a thin merged polygon that
    it cannot triangulate. If the problem polygon lies on an axial plane, the faces of brushes
    on that plane within the polygon's bounds and at most SKY_THIN across (not the large brush
    whose face is cut, nor sky brushes) are moved SKY_GAP into their brush, so they no longer
    cut the face. The gap shows what is behind them; a move that makes the map leak is undone
    by compile_map.
    A tiny problem polygon (at most TINY_PROBLEM across: where two coplanar faces of rotated
    brushes meet, their corners a fraction of a unit apart, as in de_militia) gets the face of
    the smallest brush there moved instead, whatever its size, so the faces are no longer merged.
    Faces whose text is in skip are not moved (their move made the map leak).
    Returns the new source, the number of faces moved and their texts before."""
    if len(problem) < 3:
        return source, 0, []
    axes = [k for k in range(3) if max(p[k] for p in problem) - min(p[k] for p in problem) < 0.01]
    if len(axes) != 1:
        return source, 0, []
    k = axes[0]
    value = problem[0][k]
    lo = [min(p[i] for p in problem) - 1.0 for i in range(3)]
    hi = [max(p[i] for p in problem) + 1.0 for i in range(3)]
    tiny = all(hi[i] - lo[i] <= TINY_PROBLEM + 2.0 for i in range(3))

    def on_plane(face):
        return all(abs(float(face.group(1 + 3 * j + k)) - value) < 0.01 for j in range(3))

    brushes = []
    for m in BRUSH.finditer(source):
        # (match, offset of its line in source)
        faces, at = [], m.start(1)
        for line in m.group(1).split('\n'):
            f = FACE_POINTS.search(line)
            if f:
                faces.append((f, at))
            at += len(line) + 1
        if not faces:
            continue
        if any(f.group(10).startswith('sky/') and on_plane(f) for f, _ in faces):
            continue
        brushes.append((m, faces))

    edits = []  # (start, end, text)
    for m, faces in brushes:
        points = [[float(f.group(1 + 3 * j + i)) for i in range(3)] for f, _ in faces for j in range(3)]
        bmin = [min(p[i] for p in points) for i in range(3)]
        bmax = [max(p[i] for p in points) for i in range(3)]
        if any(bmax[i] < lo[i] or bmin[i] > hi[i] for i in range(3) if i != k):
            continue
        for f, line_start in faces:
            if not on_plane(f) or f.group(0) in skip:
                continue
            # the brush lies on one side of the plane: move the face towards it
            if bmin[k] < value - 0.01 and bmax[k] <= value + 0.01:
                new = value - SKY_GAP
            elif bmax[k] > value + 0.01 and bmin[k] >= value - 0.01:
                new = value + SKY_GAP
            else:
                continue
            if (bmax[k] - bmin[k]) <= 2 * SKY_GAP:
                continue
            # only thin contacts (the end of a slab or wall): a large brush on the sky is often
            # part of the map's hull, and moving it would make the map leak
            size = [bmax[i] - bmin[i] for i in range(3) if i != k]
            if min(size) > SKY_THIN and not tiny:
                continue
            text = f.group(0)
            parts = list(f.groups())
            for j in range(3):
                parts[3 * j + k] = ('%.4f' % new).rstrip('0').rstrip('.')
            replaced = '( %s %s %s ) ( %s %s %s ) ( %s %s %s ) %s' % tuple(parts)
            start = line_start + f.start()
            edits.append((start, start + len(text), replaced, size[0] * size[1], text))
    if tiny and edits:
        edits = [min(edits, key=lambda e: e[3])]
    for start, end, text, _, _ in sorted(edits, reverse=True):
        source = source[:start] + text + source[end:]
    return source, len(edits), [e[4] for e in edits] + [e[2] for e in edits]


STUCK_AFTER = 2  # the same problem polygon after this many terrain repairs: brush repairs too
ON_FACE = 0.3  # a problem point this close to a brush face's plane is on it (nudge_brush_face)


def nudge_brush_face(source, problem, skip=frozenset()):
    """The last resort for a problem polygon on brush faces (any plane): of the brushes with a
    face whose plane holds all problem points, within the brush's bounds, the smallest gets
    that face moved SKY_GAP into the brush, so q3map no longer merges it with the coplanar faces
    around (nn_lfmjump: two pipes of rotated brushes sharing a face; sky brushes only if there
    is no other). Faces whose text is in
    skip are not moved. Returns (source, count, [the face's text before])."""
    best = None
    for m in BRUSH.finditer(source):
        faces, at = [], m.start(1)
        for line in m.group(1).split('\n'):
            f = FACE_POINTS.search(line)
            if f:
                faces.append((f, at))
            at += len(line) + 1
        if len(faces) < 4:
            continue
        points = [[float(f.group(1 + 3 * j + i)) for i in range(3)] for f, _ in faces for j in range(3)]
        lo = [min(p[i] for p in points) - 1.0 for i in range(3)]
        hi = [max(p[i] for p in points) + 1.0 for i in range(3)]
        if not all(lo[i] <= q[i] <= hi[i] for q in problem for i in range(3)):
            continue
        centre = [sum(p[i] for p in points) / len(points) for i in range(3)]
        volume = (hi[0] - lo[0]) * (hi[1] - lo[1]) * (hi[2] - lo[2])
        for f, line_start in faces:
            if f.group(0) in skip:
                continue
            a, b, c = ([float(f.group(1 + 3 * j + i)) for i in range(3)] for j in range(3))
            u = [b[i] - a[i] for i in range(3)]
            v = [c[i] - a[i] for i in range(3)]
            n = [u[1] * v[2] - u[2] * v[1], u[2] * v[0] - u[0] * v[2], u[0] * v[1] - u[1] * v[0]]
            length = sum(x * x for x in n) ** 0.5
            if length < 1e-9:
                continue
            n = [x / length for x in n]
            d = sum(n[i] * a[i] for i in range(3))
            if any(abs(sum(n[i] * q[i] for i in range(3)) - d) > ON_FACE for q in problem):
                continue
            inward = -1.0 if sum(n[i] * centre[i] for i in range(3)) < d else 1.0
            # sky brushes last: they seal the map (easyrun's rotated sky brushes)
            rank = (f.group(10).startswith('sky/'), volume)
            if best is None or rank < best[0]:
                best = (rank, f, line_start, [x * inward * SKY_GAP for x in n])
    if best is None:
        return source, 0, []
    _, f, line_start, shift = best
    parts = list(f.groups())
    for j in range(3):
        for i in range(3):
            parts[3 * j + i] = ('%.4f' % (float(parts[3 * j + i]) + shift[i])).rstrip('0').rstrip('.')
    replaced = '( %s %s %s ) ( %s %s %s ) ( %s %s %s ) %s' % tuple(parts)
    start = line_start + f.start()
    return source[:start] + replaced + source[start + len(f.group(0)):], 1, [f.group(0), replaced]


STRIP_WIDTH = 1.0  # a problem polygon narrower than this (on an axial plane) is a thin strip: removed


CURVE = re.compile(r'\n \{\n  patchDef[25]\n  \{\n   (\S+)\n   \( (\d+) (\d+) ([^)]*)\)\n\(\n(.*?)\n\)\n  \}\n \}(?=\n)', re.S)
FLAT_CURVE = 0.1  # a curve patch whose control points are this close to one plane is flat


def lift_flat_curve(source, problem, done):
    """a problem polygon on a flat curve patch: q3map merges it with the coplanar curves it
    overlaps (tankers_field's gable boards) and gets slivers. Its control points are moved LIFT
    units to its front (the side its triangles face). done holds the curves already moved (their
    first control point). Returns (source, count)."""
    for m in CURVE.finditer(source):
        rows = patch_rows(m.group(5))
        if len(rows) < 2 or len(rows[0]) < 2:
            continue
        points = [[float(x) for x in v[:3]] for row in rows for v in row]
        key = tuple(rows[0][0][:3])
        if key in done:
            continue
        lo = [min(p[i] for p in points) - 1 for i in range(3)]
        hi = [max(p[i] for p in points) + 1 for i in range(3)]
        if not all(lo[i] <= q[i] <= hi[i] for q in problem for i in range(3)):
            continue
        # the plane: across the rows (first column) x along a row (first row); the triangles face
        # that way (as in the original's vertex normals)
        a = [float(x) for x in rows[0][0][:3]]
        b = [float(x) for x in rows[-1][0][:3]]
        c = [float(x) for x in rows[0][-1][:3]]
        across = [b[i] - a[i] for i in range(3)]
        along = [c[i] - a[i] for i in range(3)]
        n = [across[1] * along[2] - across[2] * along[1], across[2] * along[0] - across[0] * along[2], across[0] * along[1] - across[1] * along[0]]
        length = sum(x * x for x in n) ** 0.5
        if length < 1e-6:
            continue
        n = [x / length for x in n]
        d = sum(n[i] * a[i] for i in range(3))
        if any(abs(sum(n[i] * p[i] for i in range(3)) - d) > FLAT_CURVE for p in points):
            continue
        if any(abs(sum(n[i] * q[i] for i in range(3)) - d) > ON_TRIANGLE for q in problem):
            continue
        body = []
        for line in m.group(5).split('\n'):
            if line.startswith('( ('):
                def move(v):
                    f = v.group(1).split()
                    f[:3] = [('%.4f' % (float(f[i]) + n[i] * LIFT)).rstrip('0').rstrip('.') for i in range(3)]
                    return '( ' + ' '.join(f) + ' )'
                line = '( ' + re.sub(r'\(\s*([^()]*?)\s*\)', move, line[2:])
            body.append(line)
        done.add(key)
        new = m.group(0)[:m.start(5) - m.start(0)] + '\n'.join(body) + m.group(0)[m.end(5) - m.start(0):]
        return source[:m.start()] + new + source[m.end():], 1
    return source, 0


def remove_thin_strip(source, patches, problem):
    """q3map merges a thin coplanar strip of terrain (the 0.75 unit fascia along a roof's eave,
    tankers_field) into one long polygon, adds points to it ("added N points for thin
    polygons") and cannot triangulate it; lifting its vertices does not help (q3map still
    merges what is within about 0.5 units). If the problem polygon is narrower than STRIP_WIDTH
    across (its points' largest distance from the line through its two farthest points), the
    terrain quads lying inside it (all four corners within 0.5 units of that band) are removed: a strip that thin is hardly visible. The patches they were in are written as
    single quads, so the rest of them stays exactly as it was. Returns the new source and the
    number of quads removed."""
    if len(problem) < 3:
        return source, 0

    def segment_distance(p, a, b):
        e = [b[i] - a[i] for i in range(3)]
        length2 = sum(x * x for x in e)
        k = max(0.0, min(1.0, sum((p[i] - a[i]) * e[i] for i in range(3)) / length2)) if length2 > 0 else 0.0
        return sum((p[i] - a[i] - k * e[i]) ** 2 for i in range(3)) ** 0.5

    # the strip's axis: its two farthest points; its width: the farthest point from that line
    a, b = max(((p, q) for p in problem for q in problem), key=lambda pq: sum((pq[0][i] - pq[1][i]) ** 2 for i in range(3)))
    if a == b:
        return source, 0
    width = max(segment_distance(p, a, b) for p in problem)
    if width >= STRIP_WIDTH:
        return source, 0

    def inside(v):
        return segment_distance(tuple(float(x) for x in v[:3]), a, b) <= width + 0.5

    pieces, at, removed = [], 0, 0
    for m, rows in patches:
        quads = []
        drop = 0
        for r in range(len(rows) - 1):
            for c in range(min(len(rows[r]), len(rows[r + 1])) - 1):
                corners = (rows[r][c], rows[r][c + 1], rows[r + 1][c], rows[r + 1][c + 1])
                if all(inside(v) for v in corners):
                    drop += 1
                else:
                    quads.append(corners)
        if not drop:
            continue
        removed += drop
        text = ''
        for q0, q1, q2, q3 in quads:
            text += '\n {\n  patchTerrainDef3\n  {\n   %s\n   ( 2 2 %s)\n(\n( ( %s ) ( %s ) )\n( ( %s ) ( %s ) )\n)\n  }\n }' % (
                m.group(1), m.group(4), ' '.join(q0), ' '.join(q1), ' '.join(q2), ' '.join(q3))
        pieces += [source[at:m.start()], text]
        at = m.end()
    pieces.append(source[at:])
    return ''.join(pieces), removed


def remove_problem_quad(source, patches, problem):
    """The last terrain repair, when lifting leaves the same problem polygon: the smallest
    terrain quad with a triangle that holds all of the problem's points (within ON_TRIANGLE)
    is removed (normandy_farm: a fan whose two edges from one vertex are a fraction of a degree
    apart; the polygon between them is a line). Its patch is written as single quads, like
    remove_thin_strip. Returns the new source and the number of quads removed (0 or 1)."""
    points = [tuple(p) for p in problem]
    best = None
    for index, (m, rows) in enumerate(patches):
        for r in range(len(rows) - 1):
            for c in range(min(len(rows[r]), len(rows[r + 1])) - 1):
                corners = [tuple(float(x) for x in v[:3]) for v in (rows[r][c], rows[r][c + 1], rows[r + 1][c], rows[r + 1][c + 1])]
                triangles = ((corners[0], corners[1], corners[2]), (corners[1], corners[3], corners[2]))
                if not any(all(point_triangle_distance(p, t) <= ON_TRIANGLE for p in points) for t in triangles):
                    continue
                size = sum(sum((corners[k][i] - corners[0][i]) ** 2 for i in range(3)) for k in (1, 2, 3))
                if best is None or size < best[0]:
                    best = (size, index, r, c)
    if best is None:
        return source, 0
    _, index, r0, c0 = best
    m, rows = patches[index]
    text = ''
    for r in range(len(rows) - 1):
        for c in range(min(len(rows[r]), len(rows[r + 1])) - 1):
            if (r, c) == (r0, c0):
                continue
            q0, q1, q2, q3 = rows[r][c], rows[r][c + 1], rows[r + 1][c], rows[r + 1][c + 1]
            text += '\n {\n  patchTerrainDef3\n  {\n   %s\n   ( 2 2 %s)\n(\n( ( %s ) ( %s ) )\n( ( %s ) ( %s ) )\n)\n  }\n }' % (
                m.group(1), m.group(4), ' '.join(q0), ' '.join(q1), ' '.join(q2), ' '.join(q3))
    return source[:m.start()] + text + source[m.end():], 1


def repair_triangulation(map_path, log, state):
    """q3map's "triangulation failed": it merges the coplanar triangles of a shader into
    polygons and cannot triangulate thin or nearly collinear ones. Decompiled terrain is the
    original compile's output, full of thin fans, so this happens to it. At the problem
    polygon, terrain patches made only of invisible slivers are removed; if there are none,
    the terrain vertices there are lifted about LIFT units off the surface, so q3map does not
    merge them with the flat ground around. When q3map crashes in the triangulation (its
    output, the problem polygon, is lost then), times out or does not say where, the middle vertex of
    every thin terrain triangle is lifted, a pass for each thickness in SLIVER_PASSES. state
    keeps what was done between attempts. Returns (removed, lifted)."""
    text = open(log, errors='replace').read()
    problem = problem_points(log)
    # q3map can also loop forever in the triangulation (its output is lost then too): a
    # timeout is taken for that, once
    timeout = 'TIMEOUT after' in text and not state.get('timed_out')
    if timeout:
        state['timed_out'] = True
    if 'triangulation failed' not in text and not q3map_crashed(log) and not timeout:
        return 0, 0
    source = open(map_path, errors='replace').read()
    patches = [(m, rows) for m, rows in ((m, patch_rows(m.group(5))) for m in PATCH.finditer(source)) if rows]
    # a problem polygon on terrain gets the terrain repairs; on brush faces the brush repairs.
    # The terrain repairs at a polygon that stays the same (STUCK_AFTER times) did not reach it:
    # then the brush repairs too
    if problem and problem == state.get('last_problem'):
        state['same'] = state.get('same', 0) + 1
    else:
        state['same'] = 0
    state['last_problem'] = problem
    on_terrain = bool(problem) and bool(fan_tips(patches, problem)) and state['same'] < STUCK_AFTER

    def move_faces(repair, message):
        """runs a brush repair (source, problem, skip) -> (source, moved, originals); the source
        before each move is kept, so compile_map can undo the last one if the map leaks"""
        new, moved_faces, originals = repair(source, problem, state.setdefault('forbidden', set()))
        if not moved_faces:
            return None
        state.setdefault('moves', []).append((source, originals, moved_faces))
        state['forbidden'].update(originals)  # each face is moved once
        open(map_path, 'w').write(new)
        state['message'] = message % moved_faces
        state['sky_step'] = moved_faces
        state['sky_moved'] = state.get('sky_moved', 0) + moved_faces
        return moved_faces, 0

    brush_repairs = bool(problem) and not on_terrain
    if brush_repairs:
        done = move_faces(repair_sky_contact, 'moved %d brush faces off the face they cut')
        if done:
            return done
    if problem:
        source, curves = lift_flat_curve(source, problem, state.setdefault('curves_lifted', set()))
        if curves:
            open(map_path, 'w').write(source)
            state['message'] = 'moved %d flat curve patches %g units forward' % (curves, LIFT)
            state['curve_step'] = curves
            state['curves_moved'] = state.get('curves_moved', 0) + curves
            return 0, curves
    if brush_repairs:
        done = move_faces(nudge_brush_face, 'moved %%d brush faces %g units into their brush' % SKY_GAP)
        if done:
            return done
    lifted = state.setdefault('lifted', {})  # position text: times lifted
    if problem:
        def distance(key):
            p = tuple(float(x) for x in key)
            return min(max(abs(a - b) for a, b in zip(p, q)) for q in problem)
        near = [(m, rows) for m, rows in patches if any(distance(v[:3]) <= NEAR for row in rows for v in row)]
        slivers = [(m, rows) for m, rows in near if patch_is_sliver(rows)]
        if slivers:
            pieces, at = [], 0
            for m, rows in slivers:
                pieces.append(source[at:m.start()])
                at = m.end()
            pieces.append(source[at:])
            open(map_path, 'w').write(''.join(pieces))
            return len(slivers), 0
        source, strip = remove_thin_strip(source, patches, problem)
        if strip:
            open(map_path, 'w').write(source)
            state['message'] = 'removed %d terrain quads of a thin strip' % strip
            state['strip_step'] = strip
            state['strip_removed'] = state.get('strip_removed', 0) + strip
            return strip, 0
        if state['same'] >= STUCK_AFTER:
            source, strip = remove_problem_quad(source, patches, problem)
            if strip:
                open(map_path, 'w').write(source)
                state['message'] = 'removed the terrain quad under a problem polygon lifting did not change'
                state['strip_step'] = strip
                state['strip_removed'] = state.get('strip_removed', 0) + strip
                return strip, 0
        # many problem places, one per q3map run: after MAP_WIDE_AFTER of them, lift the thin
        # triangles of the whole map at once (a pass of SLIVER_PASSES), then go on one by one
        if state.get('point_lifts', 0) >= MAP_WIDE_AFTER and state.get('passes', 0) < len(SLIVER_PASSES):
            height = SLIVER_PASSES[state['passes'] if 'passes' in state else 0]
            state['passes'] = state.get('passes', 0) + 1
            state['point_lifts'] = 0
            keys = {key for key in sliver_middles(patches, height) if lifted.get(key, 0) < MAX_LIFTS}
            if keys:
                source, moved = lift_vertices(source, patches, keys)
                open(map_path, 'w').write(source)
                for old, new in moved.items():
                    lifted[new] = lifted.pop(old, 0) + 1
                state['message'] = 'lifted the middle vertex of %d terrain triangles thinner than %g units (whole map)' % (len(keys), height)
                return 0, len(keys)
        state['point_lifts'] = state.get('point_lifts', 0) + 1
        # a lifted vertex can be lifted again (by another amount): q3map can still merge it with
        # a neighbour lifted by about as much
        candidates = {tuple(v[:3]) for m, rows in patches for row in rows for v in row if lifted.get(tuple(v[:3]), 0) < MAX_LIFTS}
        distances = {key: distance(key) for key in candidates}
        keys = {key for key, d in distances.items() if d <= NEAR}
        if not keys:
            keys = {key for key in fan_tips(patches, problem) if key in candidates}
        if not keys and distances:
            # the problem polygon's points are only q3map's splits: the nearest vertex
            closest = min(distances.values())
            keys = {key for key, d in distances.items() if d <= min(closest + 0.01, FAR)}
    else:
        keys = set()
        while not keys and state.get('passes', 0) < len(SLIVER_PASSES):
            height = SLIVER_PASSES[state.get('passes', 0)]
            state['passes'] = state.get('passes', 0) + 1
            keys = {key for key in sliver_middles(patches, height) if key not in lifted}
    if not keys:
        # nothing left to lift there: the terrain quad under it, the brush repairs if not tried
        if problem:
            source, strip = remove_problem_quad(source, patches, problem)
            if strip:
                open(map_path, 'w').write(source)
                state['message'] = 'removed the terrain quad under a problem polygon lifting did not change'
                state['strip_step'] = strip
                state['strip_removed'] = state.get('strip_removed', 0) + strip
                return strip, 0
        if problem and on_terrain:
            for repair, message in ((repair_sky_contact, 'moved %d brush faces off the face they cut'),
                                    (nudge_brush_face, 'moved %%d brush faces %g units into their brush' % SKY_GAP)):
                done = move_faces(repair, message)
                if done:
                    return done
        return 0, 0
    source, moved = lift_vertices(source, patches, keys)
    open(map_path, 'w').write(source)
    for old, new in moved.items():
        lifted[new] = lifted.pop(old, 0) + 1
    return 0, len(keys)


def bsp_has_vis(path):
    """whether a CoD1 bsp has visibility data (lump 28: cluster count, row size, rows); many
    custom maps were released without it (compiled leaking, or without vis)"""
    with open(path, 'rb') as f:
        data = f.read(8 + 8 * 33)
        if len(data) < 8 + 8 * 29 or data[:4] != b'IBSP':
            return True
        length, offset = struct.unpack_from('<II', data, 8 + 8 * 28)
        if length < 8:
            return False
        f.seek(offset)
        header = f.read(8)
    return len(header) == 8 and struct.unpack('<I', header[:4])[0] > 1


# the fix counts the decompiler prints at its end (decompile.log), as (pattern, label)
DECOMPILER_FIX_COUNTS = (
    (r'(\d+) sliver brush faces dropped', '%s sliver brush faces dropped'),
    (r'(\d+) brush faces written as caulk', '%s hidden brush faces caulked'),
    (r'(\d+) sealing brushes written', '%s sealing brushes'),
    (r'\d+ fitted from their triangles, (\d+) approximately', '%s curves approximated'),
    (r'(\d+) terrain grids written from the patch collision lump', '%s terrain grids from collision'),
    (r'(\d+) terrain vertices moved onto brush corners', '%s terrain vertices snapped'),
    (r'(\d+) terrain vertices welded', '%s terrain vertices welded'),
    (r'(\d+) entities outside the map commented out', '%s entities outside the map commented out'),
    (r'(\d+) terrain grids written as their draw triangles', '%s dense terrain grids written as triangles'),
    (r'(\d+) terrain patches of slivers only dropped', '%s sliver terrain patches dropped'),
    (r'(\d+) flat terrain strips dropped', '%s thin terrain strips dropped'),
    (r'(\d+) flat curves on a coplanar curve moved', '%s flat curves moved'),
    (r'(\d+) brush faces against the sky moved', '%s brush faces moved off the sky'),
    (r'(\d+) brush faces written with the original.s coarser lightmap', '%s brush faces with coarse sample size'),
)


def decompiler_fixes(map_file):
    """the decompiler fixes used for map_file (from the decompile.log next to its data folder), as a
    text for the result line; empty when none was used"""
    log = os.path.join(os.path.dirname(os.path.dirname(map_file)), 'decompile.log')
    if not os.path.exists(log):
        return ''
    text = open(log, errors='replace').read()
    used = []
    for pattern, label in DECOMPILER_FIX_COUNTS:
        m = re.search(pattern, text)
        if m and int(m.group(1)):
            used.append(label % m.group(1))
    return 'decompiler fixes: ' + ', '.join(used) if used else ''


def repair_summary(result):
    """the repairs compile_map made for q3map (passed or failed), as ', ...' parts of a result line"""
    return ((', %d invisible sliver patches removed for q3map' % result['repaired'] if result.get('repaired') else '') +
            (', %d terrain vertices lifted about %g units for q3map' % (result['lifted'], LIFT) if result.get('lifted') else '') +
            (', %d brush faces moved %g units off the faces they cut, for q3map' % (result['sky_moved'], SKY_GAP) if result.get('sky_moved') else '') +
            (', %d terrain quads of thin strips (under %g units) removed for q3map' % (result['strip_removed'], STRIP_WIDTH) if result.get('strip_removed') else '') +
            (', %d flat curve patches moved %g units forward for q3map' % (result['curves_moved'], LIFT) if result.get('curves_moved') else '') +
            (', ' + result['fixes'] if result.get('fixes') else ''))


def compile_map(map_file, new_name, logs, options, original_vis=True, block_grid=None):
    """compiles game/uo/maps/test/<new_name>.map; returns a status text or None if q3map failed

    q3map runs with its 1024 unit block grid, as the originals were compiled. With -blocksize 0
    (used until 2026-12-09) the space under a map's terrain could be one leaf too large for vis
    ("Leaf with too many portals"), and the script compiled such maps again with the grid; on a
    sample of 36 maps the grid compiled 3 more (LS_Darkness, Mink_Night, mp_uo_janguru_fukuzei).
    The batch of 2026-12-10 with the grid always on (1943 passed) lost 27 maps that compile with
    -blocksize 0 (readme, "Turning things on/off"), so that is back: -blocksize 0 first, the grid
    when the triangulation fails, the bsp ends in MAX_WINDINGS_PER_CELL, or a vis leaf has too many
    portals or faces. --always-grid (options.always_grid) uses the grid from the start."""
    # --stock: as a mapper compiles the decompiled map: q3map with its defaults (the block grid),
    # once, no repairs and no retries; what the decompiler achieves on its own
    stock = getattr(options, 'stock', False)
    if block_grid is None:
        block_grid = stock or getattr(options, 'always_grid', False)
    retry_grid = not block_grid
    maps = os.path.join(GAME, 'uo', 'maps', 'test')
    os.makedirs(maps, exist_ok=True)
    for old in glob.glob(os.path.join(maps, new_name + '.*')):
        os.remove(old)
    shutil.copy(map_file, os.path.join(maps, new_name + '.map'))
    dos_map = DOS_GAME + '\\uo\\maps\\test\\' + new_name
    flare_map = DOS_FLARE_GAME + '\\uo\\maps\\test\\' + new_name
    bsp = os.path.join(maps, new_name + '.bsp')

    timeout = getattr(options, 'timeout', None) or 3600  # per q3map step, seconds
    no_limits = getattr(options, 'no_limits', False)
    # a bsp step that takes longer is q3map hung in its triangulation bug: stop it and repair
    bsp_timeout = timeout if no_limits else min(timeout, getattr(options, 'bsp_timeout', None) or BSP_TIMEOUT * 60)
    built, repaired, lifted, state, hangs = None, 0, 0, {}, 0
    fixes = decompiler_fixes(map_file)
    for samplesize in [options.samplesize] if stock else sorted({options.samplesize, 32}):
        for attempt in range(MAX_REPAIRS + 1):
            log = os.path.join(logs, '%sbsp_%d%s.log' % ('' if block_grid else 'noblock_', samplesize, '_repair%d' % attempt if attempt else ''))
            print('    q3map bsp (samplesize %d%s)...' % (samplesize, '' if block_grid else ', blocksize 0'), flush=True)
            run_tool('q3map.exe', ['-game', 'uo', '-samplesize', str(samplesize)] + ([] if block_grid else ['-blocksize', '0']) + [dos_map], log, bsp_timeout)
            leaks = bool(re.search(r'\*+ leaked \*+', open(log, errors='replace').read()))
            if not state.get('moves'):
                state['leaked_unmoved'] = leaks  # the map leaks as decompiled (or after other repairs)
            if os.path.exists(bsp):
                if state.get('moves') and leaks and not state.get('leaked_unmoved'):
                    # a moved brush face sealed the map there: undo the last move, never again;
                    # the next leak undoes the one before
                    before, originals, count = state['moves'].pop()
                    open(os.path.join(maps, new_name + '.map'), 'w').write(before)
                    state['forbidden'].update(originals)
                    state['sky_moved'] -= count
                    os.remove(bsp)
                    print('    the map leaks with brush faces moved: the last move undone, again', flush=True)
                    continue
                built = log
                break
            if 'TIMEOUT after' in open(log, errors='replace').read():
                hangs += 1
                if hangs >= MAX_HANGS and not no_limits:
                    with open(log, 'a') as out:
                        out.write('q3map hung %d times (TIMEOUT after %d s each): given up; --no-limits to keep trying\n' % (hangs, bsp_timeout))
                    break
            if stock:
                break
            removed, moved = repair_triangulation(os.path.join(maps, new_name + '.map'), log, state)
            if not removed and not moved:
                break
            sky = state.pop('sky_step', 0) + state.pop('strip_step', 0)
            repaired += removed - sky
            lifted += moved - state.pop('curve_step', 0)
            print('    triangulation failed: %s, again' % (state.pop('message', None) or ('removed %d sliver patches' % removed if removed else 'lifted %d terrain vertices' % moved)), flush=True)
        # a larger sample size only helps when the lightmaps do not fit
        if built or not re.search(r'MAX_MAP_LIGHTING|lightmap allocation', open(log, errors='replace').read(), re.I):
            break
    if not built:
        failed = {'failed': q3map_reason(log), 'log': log, 'repaired': repaired, 'lifted': lifted, 'fixes': fixes,
                  'sky_moved': state.get('sky_moved', 0), 'strip_removed': state.get('strip_removed', 0), 'curves_moved': state.get('curves_moved', 0)}
        # the repairs did not reach it: q3map merges a face's pieces across the whole map without
        # the block grid (carentan_mg's sky ceiling); with it, as the originals were compiled
        # MAX_WINDINGS_PER_CELL: too many surfaces in one cell; the grid splits them (it compiled
        # mp_uo_ardennes1944_beta2 and mp_uo_janguru_fukuzei)
        if retry_grid and re.search(r'triangulation failed|MAX_WINDINGS_PER_CELL', open(log, errors='replace').read()):
            print('    %s: again with the 1024 unit block grid' % q3map_reason(log)[:60], flush=True)
            again = compile_map(map_file, new_name, logs, options, original_vis, True)
            if 'failed' not in again:
                again['vis'] += ' (block grid)' if again['vis'] == 'vis' else ''
                return again
        return failed
    text = open(built, errors='replace').read()
    dropped = text.count('has the same cell on both sides')

    print('    q3map vis%s...' % ('' if options.full_vis else ' -fast'), flush=True)
    vis_log = os.path.join(logs, 'vis.log' if block_grid else 'noblock_vis.log')
    vis = 'vis'
    if run_tool('q3map.exe', ['-vis'] + ([] if options.full_vis else ['-fast']) + ['-game', 'uo', dos_map], vis_log, timeout) != 0 or 'TIMEOUT' in open(vis_log, errors='replace').read():
        # only when the original has vis: without, the map is kept without vis below (like the original),
        # and a failed grid retry must not take that away (cani: its grid bsp failed)
        if retry_grid and original_vis and re.search(r'Leaf with too many (portals|faces)', open(vis_log, errors='replace').read()):
            print('    vis: a leaf with too many portals or faces: again with the 1024 unit block grid', flush=True)
            again = compile_map(map_file, new_name, logs, options, original_vis, True)
            if 'failed' in again:
                again['failed'] = 'vis: %s (with the block grid: %s)' % (q3map_reason(vis_log), again['failed'])
            else:
                again['vis'] += ' (block grid)' if again['vis'] == 'vis' else ''
            return again
        if original_vis or not os.path.exists(bsp):
            return {'failed': 'vis: ' + q3map_reason(vis_log), 'log': vis_log, 'repaired': repaired, 'lifted': lifted, 'fixes': fixes,
                    'sky_moved': state.get('sky_moved', 0), 'strip_removed': state.get('strip_removed', 0), 'curves_moved': state.get('curves_moved', 0)}
        # the original has no vis either (released leaking or not vised): the same in game
        vis = 'no vis, like the original (vis failed: %s)' % q3map_reason(vis_log)

    light, flare_extra = 'not lit', None
    if not options.no_light:
        print('    flare...', flush=True)
        if run_tool('flare.exe', ['-extra', '-sundiffusesamples', '3', '-game', 'uo', flare_map], os.path.join(logs, 'flare.log'), 7200, DOS_FLARE_GAME + '\\uotools\\bin') == 0:
            light, flare_extra = 'lit (flare -extra)', True
        elif run_tool('flare.exe', ['-sundiffusesamples', '3', '-game', 'uo', flare_map], os.path.join(logs, 'flare_plain.log'), 7200, DOS_FLARE_GAME + '\\uotools\\bin') == 0:
            light, flare_extra = 'lit (flare)', False
        else:
            light = 'flare failed, see logs'
    # the entities the decompiler commented out (collect_stray_entities) go into the finished bsp
    strays = 0
    if os.path.exists(map_file + '.strays'):
        entities = open(map_file + '.strays', encoding='latin-1').read()
        insert_entities(bsp, entities)
        strays = entities.count('{\n')
    # the .map as it compiled (with the repairs made above), for compiling it again by hand
    # (recompile_steps); the working copy in maps/ is overwritten by the next attempt
    compiled_map = os.path.join(logs, new_name + '.compiled.map')
    shutil.copy(os.path.join(maps, new_name + '.map'), compiled_map)
    return {'fixes': fixes, 'strays': strays, 'bsp': bsp,'log': built, 'dropped': dropped, 'light': light, 'vis': vis, 'repaired': repaired, 'lifted': lifted, 'sky_moved': state.get('sky_moved', 0), 'strip_removed': state.get('strip_removed', 0), 'curves_moved': state.get('curves_moved', 0),
            'compiled_map': compiled_map, 'samplesize': samplesize, 'block_grid': block_grid, 'full_vis': options.full_vis, 'flare_extra': flare_extra}


def game_index():
    """the game's own files (main, then uo overriding), for the single player _load scripts"""
    index = {}
    for pk3 in sorted(glob.glob(os.path.join(PAKS, '*.pk3'))) + sorted(glob.glob(os.path.join(PAKS_UO, '*.pk3'))):
        with zipfile.ZipFile(pk3) as z:
            for n in z.namelist():
                if not n.endswith('/'):
                    index[n.lower()] = (pk3, n)
    return index


def package(custom_pk3, built, suffix, output):
    """every file of the custom pk3 unchanged, plus each recompiled map under its new name"""
    with zipfile.ZipFile(custom_pk3) as z:
        originals = [(info, z.read(info)) for info in z.infolist() if not info.is_dir()]
    lower = {info.filename.lower(): data for info, data in originals}
    added = {}
    notes = []
    game = None

    for name, folder, bsp in built:
        new = name + suffix
        added[folder + new + '.bsp'] = open(bsp, 'rb').read()

        # files the game finds by the map name: same folder and extension, new name
        for info, data in originals:
            path = info.filename
            d, b = os.path.split(path)
            stem, ext = os.path.splitext(b)
            if stem.lower() != name.lower() or ext.lower() not in RENAMED_TYPES:
                continue
            target = (d + '/' if d else '') + new + ext
            if ext.lower() == '.gsc':
                text = data.decode('latin1')
                # calls into the map's own script go to the renamed one
                text = re.sub(r'(maps\\(?:mp\\)?)' + re.escape(name) + r'::', lambda m: m.group(1) + new + '::', text, flags=re.I)
                if folder.lower() == 'maps/':
                    # single player: the shared scripts pick weapons, sounds, ... by level.script,
                    # which _load sets from the map name; give the map a _load that keeps the old name
                    for load in ('_load', '_load_gmi'):
                        pattern = r'maps\\' + load + r'::'
                        if not re.search(pattern, text, re.I):
                            continue
                        source = lower.get('maps/%s.gsc' % load)
                        if source is None:
                            game = game or game_index()
                            if 'maps/%s.gsc' % load in game:
                                pk3, member = game['maps/%s.gsc' % load]
                                source = zipfile.ZipFile(pk3).read(member)
                        if source is None:
                            notes.append('%s: maps/%s.gsc not found, level.script will be "%s"' % (name, load, new))
                            continue
                        body, count = re.subn(r'level\.script\s*=\s*getcvar\s*\(\s*"mapname"\s*\)\s*;', 'level.script = "%s";' % name, source.decode('latin1'), flags=re.I)
                        if count != 1:
                            notes.append('%s: could not set level.script in %s' % (name, load))
                            continue
                        added['maps/%s%s.gsc' % (new, load)] = body.encode('latin1')
                        text = re.sub(pattern, 'maps\\\\' + new + load + '::', text, flags=re.I)
                data = text.encode('latin1')
                if re.search(r'getcvar\s*\(\s*"mapname"\s*\)', text, re.I):
                    notes.append('%s: the map script reads the map name; checks against "%s" now see "%s"' % (name, name, new))
            added[target] = data

        # multiplayer: an .arena entry, so the map is listed in the game
        if folder.lower() == 'maps/mp/':
            entry = None
            for info, data in originals:
                if info.filename.lower().startswith('mp/') and info.filename.lower().endswith('.arena'):
                    for block in re.findall(r'\{(.*?)\}', data.decode('latin1'), re.S):
                        if re.search(r'map\s+"%s"' % re.escape(name), block, re.I):
                            entry = block
            if entry:
                entry = re.sub(r'(map\s+")[^"]*(")', lambda m: m.group(1) + new + m.group(2), entry, count=1, flags=re.I)
                entry = re.sub(r'(longname\s+")([^"]*)(")', lambda m: m.group(1) + new + m.group(3), entry, count=1, flags=re.I)
                added['mp/%s.arena' % new] = ('{' + entry + '}\n').encode('latin1')
            else:
                added['mp/%s.arena' % new] = ('{\n\tmap\t\t"%s"\n\tlongname\t"%s"\n\tgametype\t"dm tdm sd"\n}\n' % (new, new)).encode('latin1')
                notes.append('%s: no .arena entry in the pk3, wrote one for dm tdm sd' % name)

    os.makedirs(os.path.dirname(output), exist_ok=True)
    taken = {info.filename.lower() for info, _ in originals}
    with zipfile.ZipFile(output, 'w', zipfile.ZIP_DEFLATED) as z:
        for info, data in originals:
            z.writestr(info, data, compress_type=zipfile.ZIP_DEFLATED)
        for path in sorted(added):
            if path.lower() in taken:
                notes.append('%s is in the original pk3 already; kept the original' % path)
                continue
            z.writestr(path, added[path])
    return sorted(added), notes


def extract(z, folder):
    """extractall, for archives with a file where a folder is (some custom pk3s store folders
    as empty files without the closing /: "maps" next to "maps/mp/x.bsp", or have a stray
    file named like a folder): the folder wins. The packed pk3 still has every entry."""
    folders = set()
    for name in z.namelist():
        parts = name.replace('\\', '/').split('/')
        folders.update('/'.join(parts[:i]).lower() for i in range(1, len(parts)))
    for info in z.infolist():
        name = info.filename.replace('\\', '/').rstrip('/')
        if info.is_dir() or name.lower() in folders:
            os.makedirs(os.path.join(folder, *[p for p in name.split('/') if p not in ('', '.', '..')]), exist_ok=True)
            continue
        z.extract(info, folder)


def test_pk3(custom, options, quiet=False, wine=True):
    """decompiles, compiles and packs the maps of one custom pk3; returns a dict:
    built [(name, folder, bsp)], results [text], failures [(name, stage, reason, logs folder)],
    output (pk3 path or None), files, notes, work (work folder). Raises TestError for a
    problem with the archive or the setup."""
    global DECOMPILER
    if getattr(options, 'decompiler', None):
        DECOMPILER = os.path.abspath(options.decompiler)  # another build (comparisons)
    if getattr(options, 'game', None):
        use_game_folder(os.path.abspath(options.game))  # here, not in main: batch workers are new processes on Windows
    custom = os.path.abspath(custom)
    if not zipfile.is_zipfile(custom):
        fail('%s is not a .pk3 (zip) file' % custom, 'archive')
    stem = os.path.splitext(os.path.basename(custom))[0]
    work = os.path.join(ITEMS, stem)

    try:
        with zipfile.ZipFile(custom) as z:
            bsps = [n for n in z.namelist() if re.match(r'^maps/(mp/)?[^/]+\.bsp$', n, re.I)]
            if not bsps:
                fail('no maps/*.bsp or maps/mp/*.bsp in %s' % custom, 'archive')
            original = os.path.join(work, 'original')
            if os.path.isdir(original):
                shutil.rmtree(original)
            extract(z, original)
    except (zipfile.BadZipFile, zipfile.LargeZipFile, OSError, EOFError, NotImplementedError) as e:
        fail('cannot extract %s: %s' % (os.path.basename(custom), e), 'archive')

    for extra in options.extra:
        if not zipfile.is_zipfile(extra):
            fail('%s is not a .pk3 (zip) file' % extra)
    setup(custom, options.extra, wine)
    shadertypes = install_shadertypes(original)
    built, results, failures = [], [], []
    guides = []  # per map: how it went, for recompile_steps (the single map script prints them)
    say = (lambda text: None) if quiet else (lambda text: print(text, flush=True))
    try:
        for member in bsps:
            name = os.path.splitext(os.path.basename(member))[0]
            folder = member[:len(member) - len(os.path.basename(member))]  # as the pk3 spells it
            new = name + options.suffix
            say('%s -> %s' % (member, new))
            logs = os.path.join(work, name)
            os.makedirs(logs, exist_ok=True)

            result, portals = None, options.portals
            try:
                for attempt in ([True, False] if options.portals else [False]):
                    portals = attempt
                    say('    decompiling (portals %s)...' % ('on' if portals else 'off'))
                    map_file = decompile(os.path.join(original, member), os.path.join(logs, 'decompile'), portals,
                                         strays=not options.stock)
                    # q3map takes a dot in the map name for an extension: compiled without, packed with
                    result = compile_map(map_file, new.replace('.', '_'), logs, options, bsp_has_vis(os.path.join(original, member)))
                    if 'failed' not in result and portals and result['dropped']:
                        say('    %d portals dropped by q3map (doorways would not draw): again without portals' % result['dropped'])
                        continue
                    if 'failed' not in result or not portals:
                        break
                    say('    q3map failed with portals: again without portals')
                if options.stock:
                    pass  # no retries
                elif 'failed' in result and EXACT_POINTS_RETRY.search(result['failed']):
                    # q3map's triangulation bug reacts to tiny changes of the brush planes: the plane
                    # points written exactly on the planes (exact_plane_points) are another chance
                    say('    failed in bsp: again with exact plane points')
                    map_file = decompile(os.path.join(original, member), os.path.join(logs, 'decompile'), portals, exact_points=True)
                    exact = compile_map(map_file, new.replace('.', '_'), logs, options, bsp_has_vis(os.path.join(original, member)))
                    if 'failed' not in exact:
                        result = exact
                        result['exact_points'] = True
                if not options.stock and 'failed' in result and EXACT_POINTS_RETRY.search(result['failed']):
                    # narrow brush faces pressed against a sky face leave long thin holes q3map cannot
                    # triangulate (narvik, mp_maaloy_final); the decompiler moves them apart only on
                    # request (separate_touching_faces), as it breaks more maps than it fixes
                    say('    failed in bsp: again with faces moved off the sky')
                    map_file = decompile(os.path.join(original, member), os.path.join(logs, 'decompile'), portals, sky_faces=True)
                    sky = compile_map(map_file, new.replace('.', '_'), logs, options, bsp_has_vis(os.path.join(original, member)))
                    if 'failed' not in sky:
                        result = sky
                        result['sky_faces'] = True
                if 'failed' in result and not options.stock:
                    # the decompiler fixes may be what breaks this map: once more without them
                    say('    failed: again without the decompiler fixes (%s)' % ', '.join(DECOMPILER_FIXES))
                    map_file = decompile(os.path.join(original, member), os.path.join(logs, 'decompile'), portals, fixes=False)
                    without = compile_map(map_file, new.replace('.', '_'), logs, options, bsp_has_vis(os.path.join(original, member)))
                    if 'failed' not in without:
                        result = without
                        result['no_fixes'] = True
                if not options.portals and not options.stock and 'failed' in result and 'MAX_WINDINGS_PER_CELL' in result['failed']:
                    # without portals the map is one cell, too many surfaces for it: with the cells back
                    say('    too many surfaces for one cell: again with portals')
                    map_file = decompile(os.path.join(original, member), os.path.join(logs, 'decompile'), True)
                    with_portals = compile_map(map_file, new.replace('.', '_'), logs, options, bsp_has_vis(os.path.join(original, member)))
                    if 'failed' in with_portals:
                        result['failed'] += ' (with portals: %s)' % with_portals['failed']
                    else:
                        result, portals = with_portals, True
            except TestError as e:
                if e.stage != 'decompile':
                    raise
                failures.append((name, 'decompile', str(e), logs))
                results.append('%s: %s' % (name, e))
                guides.append({'name': name, 'failed': 'decompile', 'reason': str(e), 'logs': logs})
                continue
            if 'failed' in result:
                tried = repair_summary(result)[2:]
                reason = result['failed'] + ('; tried: ' + tried if tried else '')
                failures.append((name, 'compile', reason, logs))
                results.append('%s: q3map failed: %s (logs in %s)' % (name, reason, logs))
                guides.append({'name': name, 'failed': 'compile', 'reason': result['failed'], 'log': result.get('log'), 'logs': logs,
                               'map': map_file})
                continue
            built.append((name, folder, result['bsp']))
            guides.append({'name': name, 'new': new.replace('.', '_'), 'folder': folder, 'result': result, 'portals': portals})
            results.append('%s -> %s: compiled, portals %s, %s%s' % (name, new, 'on' if portals else 'off', result['light'],
                           (', ' + result['vis'] if result['vis'] != 'vis' else '') +
                           (', ONLY WITHOUT THE DECOMPILER FIXES (%s): a fix breaks this map' % ', '.join(DECOMPILER_FIXES) if result.get('no_fixes') else '') +
                           (', with exact plane points (it failed without)' if result.get('exact_points') else '') +
                           (', with brush faces moved off the sky (separate_touching_faces; it failed without)' if result.get('sky_faces') else '') +
                           (', %d portals dropped by q3map (those doorways do not draw)' % result['dropped'] if portals and result['dropped'] else '') +
                           repair_summary(result) +
                           (', %d entities outside the sealed map kept from q3map and put back into the bsp' % result['strays'] if result.get('strays') else '')))
    finally:
        for link in glob.glob(os.path.join(GAME, 'uo', 'zz[yz]_*.pk3')):
            if os.path.islink(link) or WINDOWS:  # Windows: hard links or copies, made by setup
                os.remove(link)

    output, files, notes = None, [], []
    if built:
        output = os.path.join(options.output or os.path.join(WORK, 'output'), stem + options.suffix + '.pk3')
        files, notes = package(custom, built, options.suffix, output)
    if shadertypes:
        notes.append('shader types from the pk3 installed for q3map as world/: %s' % ', '.join(shadertypes))
    if not quiet:
        # the .map that compiled, next to the test pk3, for compiling it by hand (recompile_steps);
        # not in batch runs (quiet), where they would fill the output folder
        for guide in guides:
            if 'result' in guide:
                guide['map'] = os.path.join(options.output or os.path.join(WORK, 'output'), guide['new'] + '.map')
                os.makedirs(os.path.dirname(guide['map']), exist_ok=True)
                shutil.copy(guide['result']['compiled_map'], guide['map'])
    return {'built': built, 'results': results, 'failures': failures, 'output': output, 'files': files, 'notes': notes, 'work': work,
            'guides': guides, 'shadertypes': shadertypes}


def recompile_steps(guide, options, shadertypes):
    """what a mapper does to compile one tested map themselves, with what worked in the test (or,
    for a map that failed, what to try): text lines for the end of the single map script"""
    name = guide['name']
    if guide.get('failed') == 'decompile':
        return ['%s: the decompiler failed (%s). Its log: %s' % (name, guide['reason'], os.path.join(guide['logs'], 'decompile', 'decompile.log')),
                '  Please report this map: the decompiler should not fail on a valid BSP.']
    if guide.get('failed'):
        reason = guide['reason']
        lines = ['%s did not compile: %s' % (name, reason),
                 '  The decompiled map: %s' % guide['map'],
                 '  q3map\'s log: %s' % (guide.get('log') or guide['logs'])]
        if re.search(r'MAX_WINDINGS_PER_CELL', reason) and not options.portals:
            lines.append('  Try: run this script again with --portals (the map has too many surfaces for one cell).')
        elif re.search(r'hung|TIMEOUT', reason):
            lines.append('  Try: run this script again with --no-limits (q3map hung; given more time it sometimes finishes).')
        elif re.search(r'triangulation|Problem face|Degenerate triangle|crashed', reason):
            lines += ['  q3map\'s triangulation bug, which the repairs did not get past. The log names the points of',
                      '  the polygon it failed on: open the decompiled map in Radiant, move or delete the small piece of',
                      '  geometry there, and compile it as in readme.txt, section 3.']
        elif re.search(r'leak|LoadPortals', reason):
            lines += ['  The map leaks: q3map wrote a .lin file with the path of the leak in %s.' % os.path.join(GAME, 'uo', 'maps', 'test'),
                      '  Load it in Radiant with the map (pointfile), close the gap, then compile it as in readme.txt,',
                      '  section 3.']
        elif re.search(r'MAX_MAP_LIGHTING|lightmap allocation', reason, re.I):
            lines.append('  The lightmaps do not fit even at -samplesize 32: compile without lighting, or with a larger sample size.')
        else:
            lines.append('  See readme.txt, section 3, for what the common q3map errors mean.')
        return lines

    result, new = guide['result'], guide['new']
    folder = guide['folder'].strip('/').replace('/', os.sep) or 'maps'
    lines = ['%s compiled. To compile it yourself:' % name, '']
    how = []
    if result.get('exact_points'):
        how.append('exact plane points')
    if result.get('sky_faces'):
        how.append('brush faces moved off the sky')
    if result.get('no_fixes'):
        how.append('the decompiler fixes off')
    if guide['portals']:
        how.append('cell portals rebuilt')
    repairs = repair_summary(dict(result, fixes=''))[2:]
    lines.append('  1. Use this map file: %s' % guide['map'])
    if how or repairs:
        lines.append('     It is the decompiled map%s%s, as it compiled.' % (' (decompiled with %s)' % ', '.join(how) if how else '',
                                                                       '; with these repairs: ' + repairs if repairs else ''))
    lines.append('     Put it into <game>%suo%s%s%s (<game>: the Call of Duty folder). Its file name is the map name: %s,'
                 % (os.sep, os.sep, folder, os.sep, new))
    lines.append('     next to the original. Renamed to %s.map it replaces the original map.' % name)
    lines.append('  2. The map\'s own .pk3%s must be in the game\'s main or uo folder (textures, models).'
                 % (' and %s' % ', '.join(os.path.basename(e) for e in options.extra) if options.extra else ''))
    step = 3
    if shadertypes:
        lines.append('  %d. Copy these shader types from the shadertypes folder in the map\'s .pk3 into uo%sshadertypes%sworld%s'
                     % (step, os.sep, os.sep, os.sep))
        lines.append('     (as <name>.stype; q3map does not read them from the .pk3): %s' % ', '.join(shadertypes))
        step += 1
    path = '%s%s%s.map' % (folder, os.sep, new)
    lines.append('  %d. Compile it with the mod tools (uotools%sbin), with the settings that worked here:' % (step, os.sep))
    lines.append('       q3map -game uo -samplesize %d%s <game>%suo%s%s'
                 % (result['samplesize'], '' if result['block_grid'] else ' -blocksize 0', os.sep, os.sep, path))
    if result['vis'].startswith('no vis'):
        lines.append('       (no vis: it fails on this map, and the original was released without vis as well)')
    else:
        lines.append('       q3map -vis%s -game uo <game>%suo%s%s' % ('' if result['full_vis'] else ' -fast', os.sep, os.sep, path))
    if result['flare_extra'] is None:
        lines.append('       flare -extra -sundiffusesamples 3 -game uo <game>%suo%s%s   (not tested here%s)'
                     % (os.sep, os.sep, path, ': --no-light' if options.no_light else ': flare failed, see the logs'))
    else:
        lines.append('       flare%s -sundiffusesamples 3 -game uo <game>%suo%s%s' % (' -extra' if result['flare_extra'] else '', os.sep, os.sep, path))
    lines.append('     (flare needs a folder named "game" in the path to the game folder: readme.txt, section 3)')
    step += 1
    if result.get('strays'):
        lines.append('  %d. %d entities sat outside the sealed map in the original (added to its BSP after it was compiled).'
                     % (step, result['strays']))
        lines.append('     They are commented out in the map ("// entity outside the map"), else q3map would find a leak; the')
        lines.append('     test .pk3 has them put back into the BSP. Move them inside the map, or leave them out.')
        step += 1
    if guide['portals'] and result.get('dropped'):
        lines.append('  Note: q3map dropped %d cell portals; those doorways will not draw through.' % result['dropped'])
    lines.append('  The map\'s other files (its .gsc script, .arena entry, levelshot, ...) are in the test .pk3 under the')
    lines.append('  name %s; for the original name, use the original .pk3\'s.' % new)
    return lines


def default_options(**changes):
    options = argparse.Namespace(suffix='1', portals=False, full_vis=False, no_light=False, samplesize=16, extra=[], output=None, timeout=None,
                                 bsp_timeout=None, no_limits=False, always_grid=False, decompiler=None, stock=False, game=None)
    for key, value in changes.items():
        setattr(options, key, value)
    return options


def main():
    parser = argparse.ArgumentParser(description='Decompile and recompile the maps of a custom .pk3 for testing.')
    parser.add_argument('pk3')
    parser.add_argument('--suffix', default='1')
    parser.add_argument('--portals', action='store_true')
    parser.add_argument('--full-vis', action='store_true')
    parser.add_argument('--no-light', action='store_true')
    parser.add_argument('--samplesize', type=int, default=16)
    parser.add_argument('--with', dest='extra', action='append', default=[], metavar='P.pk3')
    parser.add_argument('--timeout', type=float, default=60, metavar='MINUTES')
    parser.add_argument('--bsp-timeout', type=float, default=BSP_TIMEOUT, metavar='MINUTES')
    parser.add_argument('--no-limits', action='store_true')
    parser.add_argument('--always-grid', action='store_true')
    parser.add_argument('--stock', action='store_true')
    parser.add_argument('--decompiler', metavar='PATH')
    parser.add_argument('--game', metavar='FOLDER')
    options = parser.parse_args()
    options.output = None
    options.timeout = options.timeout * 60
    options.bsp_timeout = options.bsp_timeout * 60

    try:
        r = test_pk3(options.pk3, options)
    except TestError as e:
        sys.exit('ERROR: %s' % e)
    print()
    for line in r['results']:
        print(line)
    if r['built']:
        print('\nwrote %s' % r['output'])
        print('  all files of %s, plus:' % os.path.basename(options.pk3))
        for path in r['files']:
            print('    ' + path)
        for note in r['notes']:
            print('  note: ' + note)
        print('\nTo try it in the game: put it in the game\'s main (CoD) or uo (United Offensive) folder and load it with')
        for name, _, _ in r['built']:
            print('  /devmap %s%s      (the original: /devmap %s)' % (name, options.suffix, name))

    # what to do next, map by map: compile it yourself the way that worked, or what to try
    print('\n' + '=' * 78)
    print('Next steps')
    print('=' * 78)
    for guide in r['guides']:
        print()
        for line in recompile_steps(guide, options, r['shadertypes']):
            print(line)
    if not r['built']:
        sys.exit(1)


if __name__ == '__main__':
    main()
