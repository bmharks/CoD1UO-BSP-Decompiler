#!/usr/bin/env python3
"""Test decompiling and recompiling every single multiplayer map in a folder of custom maps.

usage: ./decompile_and_test_batch.py [folder] [options]      (folder: maps/ in this repo)
       py decompile_and_test_batch.py [folder] [options]     (Windows)

Each .pk3 (or .zip) in the folder is checked first, and skipped, with the reason written to
skipped.log, if it is:
  - not a zip archive at all (.tmp, saved web pages, ...)
  - corrupted (unreadable directory, or a file in it fails its CRC check)
  - a map pack (more than one BSP)
  - not a multiplayer map (no maps/mp/*.bsp: single player maps, or no map at all, e.g.
    a texture, model or mod pack)
  - not a CoD1 / United Offensive BSP (e.g. a Call of Duty 2 map)
A .zip that holds no maps itself but exactly one .pk3 is tested through that .pk3 (zips of
several .pk3 files count as map packs).

The others go through decompile_and_test.py: decompile, q3map (bsp, vis), flare (with --light),
and a <name>1.pk3 with every file of the original plus the recompiled map as <map>1.

Results (in custom_test/batch/ unless --results is given):
  output/          the recompiled .pk3 files (or --output)
  passed.log       one line per map that recompiled: file, map, how it went (with the
                   repairs made for q3map and the decompiler fixes used, and their counts)
  skipped.log      one line per skipped file, with the reason
  failed.log       one line per failure: file, map, stage (archive / decompile / compile /
                   script), reason (with "tried:" the repairs and decompiler fixes of the
                   failed compile), and where its files are
  failed/<name>/   the work files of each failure (extracted pk3, decompiled .map, compile
                   logs) for diagnosing; work files of maps that pass are deleted
  progress.txt     counts so far and the maps being worked on

The logs are tab separated. A second run continues where the first stopped: files already
in a log are not tested again (--retry-failed tests the failed ones again).

options:
  --output DIR       where the recompiled .pk3 files go
  --results DIR      where the logs and failed/ go (default custom_test/batch)
  --jobs N           maps tested at once (default: half the physical CPU cores; more ran
                     out of memory with flare and other programs open)
  --limit N          test at most N maps in this run
  --timeout M        minutes q3map may take for the vis step of a map (default 10; most
                     maps take seconds). A map that takes longer is stopped and logged as
                     failed (TIMEOUT), with its files kept.
  --bsp-timeout M    minutes for one q3map bsp attempt (default 6). Longer is q3map hung in
                     its triangulation bug: the terrain is repaired and the map compiled
                     again, up to 3 hangs (see decompile_and_test.py).
  --no-limits        for tricky maps (e.g. with --retry-failed): no bsp limit of its own (the
                     bsp step gets --timeout too) and no limit on hangs. Raise --timeout with
                     it, e.g. --timeout 60.
  --light            light the maps with flare (much slower; off by default, so the
                     recompiled maps have no lightmaps)
  --portals          rebuild cell portals (falls back to none per map, see decompile_and_test.py)
  --retry-failed     test the files in failed.log again
  --always-grid      q3map bsp with the block grid from the start (by default -blocksize 0
                     first and the grid as a retry, see decompile_and_test.py)
  --stock            compile as a mapper would: stock q3map, once, no repairs or retries
  --decompiler PATH  another bsp_decompiler build than bin/bsp_decompiler (comparisons)
  --keep             keep the work files of maps that pass too
  --game FOLDER      the installed game: its main and uo folders instead of paks/ and paks/uo/
"""
import argparse
import glob
import os
import re
import shutil
import struct
import sys
import tempfile
import time
import traceback
import zipfile

sys.dont_write_bytecode = True  # no __pycache__ in the repo
sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
import decompile_and_test as single  # noqa: E402

BSP_VERSION = 59  # Call of Duty and United Offensive


def bsp_version(z, member):
    with z.open(member) as f:
        head = f.read(8)
    if len(head) < 8 or head[:4] != b'IBSP':
        return None
    return struct.unpack('<i', head[4:8])[0]


def bad_file(z):
    """the first file (not folder entry) in the archive that fails to read or its CRC check"""
    for info in z.infolist():
        if info.is_dir() or info.filename.endswith('/'):
            continue
        try:
            with z.open(info) as f:
                while f.read(1 << 20):
                    pass
        except Exception:  # CRC error, damaged compressed data (zlib.error), unsupported method, ...
            return info.filename
    return None


def classify(path, scratch):
    """returns ('test', pk3 path to test, map name) or ('skip', reason, None)"""
    if not zipfile.is_zipfile(path):
        with open(path, 'rb') as f:
            head = f.read(512)
        if head.startswith(b'PK'):
            return 'skip', 'corrupted archive (truncated or damaged: no zip directory; %d bytes)' % os.path.getsize(path), None
        if re.search(rb'<!doctype|<html|<!--|^GET |^HTTP/', head.lower()):
            return 'skip', 'not a zip/pk3 archive (web page or HTTP response)', None
        return 'skip', 'not a zip/pk3 archive', None
    try:
        with zipfile.ZipFile(path) as z:
            names = [n for n in z.namelist() if not n.endswith('/')]
            bsps = [n for n in names if re.match(r'^maps/(mp/)?[^/]+\.bsp$', n, re.I)]
            if not bsps and path.lower().endswith('.zip'):
                # a download archive: one .pk3 inside is the map
                inner = [n for n in names if n.lower().endswith('.pk3')]
                if len(inner) > 1:
                    return 'skip', 'map pack (zip of %d .pk3 files)' % len(inner), None
                if len(inner) == 1:
                    bad = bad_file(z)
                    if bad:
                        return 'skip', 'corrupted archive (cannot read %s: CRC error or damaged data)' % bad, None
                    folder = tempfile.mkdtemp(dir=scratch)
                    target = os.path.join(folder, os.path.basename(inner[0]))
                    with z.open(inner[0]) as src, open(target, 'wb') as dst:
                        shutil.copyfileobj(src, dst)
                    kind, what, name = classify(target, scratch)
                    if kind == 'skip':
                        return kind, '%s (in %s)' % (what, inner[0]), None
                    return kind, what, name
            if not bsps:
                return 'skip', 'no map (no maps/*.bsp; texture, model or mod archive)', None
            if len(bsps) > 1:
                return 'skip', 'map pack (%d maps: %s)' % (len(bsps), ', '.join(os.path.splitext(os.path.basename(b))[0] for b in bsps[:6]) + (', ...' if len(bsps) > 6 else '')), None
            if not bsps[0].lower().startswith('maps/mp/'):
                return 'skip', 'not a multiplayer map (%s)' % bsps[0], None
            version = bsp_version(z, bsps[0])
            if version != BSP_VERSION:
                return 'skip', 'not a CoD1/UO BSP (%s)' % ('version %d' % version if version is not None else 'no IBSP header'), None
            bad = bad_file(z)
            if bad:
                return 'skip', 'corrupted archive (cannot read %s: CRC error or damaged data)' % bad, None
            return 'test', path, os.path.splitext(os.path.basename(bsps[0]))[0]
    except Exception as e:  # any archive that cannot be read is corrupted
        return 'skip', 'corrupted archive (%s: %s)' % (type(e).__name__, str(e).strip()), None


def clean(text):
    return re.sub(r'\s+', ' ', str(text)).strip()


def logged(path, column=0):
    if not os.path.exists(path):
        return set()
    return {line.split('\t')[column] for line in open(path, encoding='utf-8', errors='replace') if line.strip()}


def append(path, *fields):
    with open(path, 'a', encoding='utf-8') as f:
        f.write('\t'.join(clean(x) for x in fields) + '\n')


# ---- worker processes: each has its own compiler game folder (custom_test/jobs/<n>) ----

def job_markers(index=None):
    """texts in the command lines of a job's tools: wine's (the DOS game path) and the
    decompiler's (the job folder); all jobs' with no index"""
    if index is None:
        return ['K:\\jobs\\', os.path.join(single.WORK, 'jobs') + os.sep]
    return ['K:\\jobs\\%d\\' % index, os.path.join(single.WORK, 'jobs', str(index)) + os.sep]


def stop_tools(index=None):
    """kills the q3map / flare / decompiler processes of one job (or all); twice, for a tool
    that was being started during the first pass"""
    for attempt in range(2):
        for marker in job_markers(index):
            single.kill_processes(marker)
        if attempt == 0:
            time.sleep(1)


def watch_main(main_pid, index):
    """in a worker: when the main process is gone (interrupted, closed, killed), stops this
    job's tools and the worker, instead of finishing the map for nobody"""
    if single.WINDOWS:
        return  # the job object of the main process (kill_with_main) stops the workers and their tools
    import threading
    def watch():
        while True:
            time.sleep(2)
            try:
                os.kill(main_pid, 0)  # (on Windows this would end the process)
            except ProcessLookupError:
                stop_tools(index)
                os._exit(1)
            except OSError:
                pass
    threading.Thread(target=watch, daemon=True).start()


def kill_with_main():
    """Windows: puts this process into a job object that ends every process in it when this one
    ends (closed, killed or interrupted): the workers and their q3map / flare / decompiler are
    started in it too"""
    import ctypes
    from ctypes import wintypes
    kernel32 = ctypes.WinDLL('kernel32', use_last_error=True)
    kernel32.CreateJobObjectW.restype = wintypes.HANDLE
    kernel32.GetCurrentProcess.restype = wintypes.HANDLE
    kernel32.SetInformationJobObject.argtypes = (wintypes.HANDLE, ctypes.c_int, ctypes.c_void_p, wintypes.DWORD)
    kernel32.AssignProcessToJobObject.argtypes = (wintypes.HANDLE, wintypes.HANDLE)

    class BasicLimits(ctypes.Structure):
        _fields_ = [('PerProcessUserTimeLimit', ctypes.c_int64), ('PerJobUserTimeLimit', ctypes.c_int64), ('LimitFlags', wintypes.DWORD),
                    ('MinimumWorkingSetSize', ctypes.c_size_t), ('MaximumWorkingSetSize', ctypes.c_size_t), ('ActiveProcessLimit', wintypes.DWORD),
                    ('Affinity', ctypes.c_size_t), ('PriorityClass', wintypes.DWORD), ('SchedulingClass', wintypes.DWORD)]

    class IoCounters(ctypes.Structure):
        _fields_ = [(n, ctypes.c_uint64) for n in ('ReadOperationCount', 'WriteOperationCount', 'OtherOperationCount',
                                                   'ReadTransferCount', 'WriteTransferCount', 'OtherTransferCount')]

    class ExtendedLimits(ctypes.Structure):
        _fields_ = [('BasicLimitInformation', BasicLimits), ('IoInfo', IoCounters), ('ProcessMemoryLimit', ctypes.c_size_t),
                    ('JobMemoryLimit', ctypes.c_size_t), ('PeakProcessMemoryUsed', ctypes.c_size_t), ('PeakJobMemoryUsed', ctypes.c_size_t)]

    job = kernel32.CreateJobObjectW(None, None)
    limits = ExtendedLimits()
    limits.BasicLimitInformation.LimitFlags = 0x2000  # JOB_OBJECT_LIMIT_KILL_ON_JOB_CLOSE
    if not job or not kernel32.SetInformationJobObject(job, 9, ctypes.byref(limits), ctypes.sizeof(limits)) or \
            not kernel32.AssignProcessToJobObject(job, kernel32.GetCurrentProcess()):
        print('note: could not tie the jobs to this window (error %d); after closing it, end leftover q3map.exe in the Task Manager'
              % ctypes.get_last_error(), flush=True)
    kill_with_main.job = job  # the handle stays open while this process lives


def worker_init(indexes, main_pid):
    import signal
    signal.signal(signal.SIGINT, signal.SIG_IGN)  # Ctrl+C is handled by the main process
    sys.stdout = open(os.devnull, 'w')  # the step messages of parallel maps would interleave
    index = indexes.get()
    single.use_job_folder(index)
    watch_main(main_pid, index)


def worker_test(f, pk3, name, options, keep, failed_dir):
    """tests one pk3; returns (file, map, 'passed', text) or (file, map, 'failed', [(map, stage, reason, folder)])"""
    stem = os.path.splitext(os.path.basename(pk3))[0]
    work = os.path.join(single.ITEMS, stem)
    t0 = time.time()
    failures = []
    try:
        r = single.test_pk3(pk3, options, quiet=True, wine=False)
        failures, work = r['failures'], r['work']
        if r['built']:
            built_name = r['built'][0][0]
            summary = [x for x in r['results'] if x.startswith(built_name + ' ->')]
            text = '%s; %s; %d s%s' % (summary[0].split(': ', 1)[1] if summary else 'compiled', os.path.basename(r['output']), time.time() - t0,
                                        ('; notes: ' + ' | '.join(r['notes'])) if r['notes'] else '')
    except single.TestError as e:
        failures = [(name, e.stage, str(e), e.logs or work)]
    except Exception:
        failures = [(name, 'script', traceback.format_exc().strip().split('\n')[-1], work)]
        os.makedirs(work, exist_ok=True)
        with open(os.path.join(work, 'script_error.txt'), 'w') as out:
            out.write(traceback.format_exc())
    finally:
        # the compiled files are in the pk3 (or the work folder) now
        test = os.path.join(single.GAME, 'uo', 'maps', 'test')
        for leftover in os.listdir(test) if os.path.isdir(test) else []:
            os.remove(os.path.join(test, leftover))

    if failures:
        target = os.path.join(failed_dir, stem)
        shutil.rmtree(target, ignore_errors=True)
        if os.path.isdir(work):
            shutil.move(work, target)
            for copy in glob.glob(os.path.join(target, '*', 'decompile', single.DECOMPILER_COPY)):
                os.remove(copy)  # 8 MB each; the one in bin/ is the same
        return f, name, 'failed', [(m, stage, reason, target) for m, stage, reason, _ in failures]
    if not keep:
        shutil.rmtree(work, ignore_errors=True)
    return f, name, 'passed', text


def physical_cores():
    """physical CPU cores (CPU threads / 2 when /proc/cpuinfo does not tell)"""
    cores = set()
    try:
        physical = None
        for line in open('/proc/cpuinfo'):
            key, _, value = line.partition(':')
            if key.strip() == 'physical id':
                physical = value.strip()
            elif key.strip() == 'core id':
                cores.add((physical, value.strip()))
    except OSError:
        pass
    return len(cores) or max(1, (os.cpu_count() or 2) // 2)


def main():
    import concurrent.futures
    import multiprocessing

    parser = argparse.ArgumentParser(description='Test decompiling and recompiling every single multiplayer map in a folder.')
    parser.add_argument('folder', nargs='?', default=os.path.join(single.REPO, 'maps'))
    parser.add_argument('--output')
    parser.add_argument('--results', default=os.path.join(single.WORK, 'batch'))
    parser.add_argument('--jobs', type=int, default=max(1, physical_cores() // 2))
    parser.add_argument('--limit', type=int)
    parser.add_argument('--timeout', type=float, default=10, metavar='MINUTES')
    parser.add_argument('--bsp-timeout', type=float, default=single.BSP_TIMEOUT, metavar='MINUTES')
    parser.add_argument('--no-limits', action='store_true')
    parser.add_argument('--light', action='store_true')
    parser.add_argument('--portals', action='store_true')
    parser.add_argument('--retry-failed', action='store_true')
    parser.add_argument('--always-grid', action='store_true')
    parser.add_argument('--stock', action='store_true')
    parser.add_argument('--decompiler', metavar='PATH')
    parser.add_argument('--keep', action='store_true')
    parser.add_argument('--game', metavar='FOLDER')
    args = parser.parse_args()
    if single.WINDOWS:
        kill_with_main()

    results = os.path.abspath(args.results)
    output = os.path.abspath(args.output or os.path.join(results, 'output'))
    failed_dir = os.path.join(results, 'failed')
    scratch = os.path.join(results, 'tmp')
    shutil.rmtree(scratch, ignore_errors=True)
    for d in (results, output, failed_dir, scratch):
        os.makedirs(d, exist_ok=True)
    passed_log, skipped_log, failed_log = (os.path.join(results, n) for n in ('passed.log', 'skipped.log', 'failed.log'))
    progress = os.path.join(results, 'progress.txt')

    done = logged(passed_log) | logged(skipped_log)
    if not args.retry_failed:
        done |= logged(failed_log)
    elif os.path.exists(failed_log):
        os.rename(failed_log, failed_log + '.%d' % int(time.time()))

    files = sorted(f for f in os.listdir(args.folder) if os.path.isfile(os.path.join(args.folder, f)))
    todo = [f for f in files if f not in done]
    print('%d files, %d already done, %d to check; %d jobs, lighting %s' % (len(files), len(files) - len(todo), len(todo), args.jobs, 'on' if args.light else 'off'), flush=True)

    # work folders left by an interrupted run (their maps were not logged and are tested again)
    for stale in glob.glob(os.path.join(single.WORK, 'jobs', '*', 'work')) + glob.glob(os.path.join(single.WORK, 'jobs', '*', 'Call of Duty', 'uo', 'maps', 'test')):
        shutil.rmtree(stale, ignore_errors=True)

    # checks that stop everything (tools, paks, wine) before starting the workers
    single.prepare_wine()
    options = single.default_options(no_light=not args.light, portals=args.portals, output=output, timeout=args.timeout * 60,
                                    bsp_timeout=args.bsp_timeout * 60, no_limits=args.no_limits, always_grid=args.always_grid, stock=args.stock,
                                    decompiler=os.path.abspath(args.decompiler) if args.decompiler else None,
                                    game=os.path.abspath(args.game) if args.game else None)

    counts = {'passed': 0, 'failed': 0, 'skipped': 0}
    started = time.time()
    running = {}  # future -> (file, map, start time, scratch folder)
    # job numbers for the workers; a plain queue, handed over when each worker starts (a Manager
    # would be one more process, left running when the main process is killed)
    indexes = multiprocessing.get_context().Queue()
    for i in range(args.jobs):
        indexes.put(i)
    pool = concurrent.futures.ProcessPoolExecutor(max_workers=args.jobs, initializer=worker_init, initargs=(indexes, os.getpid()))

    def write_progress():
        with open(progress, 'w') as out:
            out.write('%s: %d passed, %d failed, %d skipped this run\n' % (time.strftime('%Y-%m-%d %H:%M:%S'), counts['passed'], counts['failed'], counts['skipped']))
            for f, name, t0, _ in running.values():
                out.write('  running %d s: %s (%s)\n' % (time.time() - t0, f, name))

    def collect(block):
        finished, _ = concurrent.futures.wait(list(running), timeout=None if block else 0, return_when=concurrent.futures.FIRST_COMPLETED)
        for future in finished:
            f, name, t0, item_scratch = running.pop(future)
            shutil.rmtree(item_scratch, ignore_errors=True)
            try:
                _, _, status, detail = future.result()
            except Exception as e:  # the worker process died
                status, detail = 'failed', [(name, 'script', 'worker crashed: %s' % e, '')]
            if status == 'passed':
                append(passed_log, f, name, detail)
                print('  passed: %s (%d s)' % (f, time.time() - t0), flush=True)
            else:
                for m, stage, reason, folder in detail:
                    append(failed_log, f, m, stage, reason, folder)
                print('  FAILED (%s): %s: %s' % (detail[0][1], f, clean(detail[0][2])[:160]), flush=True)
            counts[status] += 1
        if finished:
            write_progress()

    # closing the terminal or a kill stops the run like Ctrl+C: workers and their tools too
    import signal
    def stop(signum, frame):
        raise KeyboardInterrupt
    for name in ('SIGTERM', 'SIGHUP', 'SIGBREAK'):  # SIGHUP: POSIX only, SIGBREAK: Windows only
        if hasattr(signal, name):
            signal.signal(getattr(signal, name), stop)

    submitted = 0
    try:
        for index, f in enumerate(todo):
            if args.limit is not None and submitted >= args.limit:
                break
            path = os.path.join(args.folder, f)
            item_scratch = tempfile.mkdtemp(dir=scratch)
            try:
                kind, what, name = classify(path, item_scratch)
            except Exception as e:  # never stop the run over one file
                kind, what, name = 'skip', 'could not check the archive (%s: %s)' % (type(e).__name__, e), None
            if kind == 'skip':
                shutil.rmtree(item_scratch, ignore_errors=True)
                append(skipped_log, f, what)
                counts['skipped'] += 1
                continue
            while len(running) >= args.jobs:
                collect(True)
            print('[%d/%d] %s (%s)' % (index + 1, len(todo), f, name), flush=True)
            future = pool.submit(worker_test, f, what, name, options, args.keep, failed_dir)
            running[future] = (f, name, time.time(), item_scratch)
            submitted += 1
            write_progress()
            collect(False)
        while running:
            collect(True)
        pool.shutdown()
    except Exception:
        # a bug in this script: the maps already running still finish and are logged, so a
        # second run does not test them again
        traceback.print_exc()
        print('\nerror: letting the %d running maps finish, then stopping' % len(running), flush=True)
        while running:
            collect(True)
        pool.shutdown()
        raise
    except KeyboardInterrupt:
        print('\ninterrupted: stopping the jobs; run again to continue (unfinished maps are tested again)', flush=True)
        # the worker list first: shutdown() forgets it
        workers = list((getattr(pool, '_processes', None) or {}).values())
        pool.shutdown(wait=False, cancel_futures=True)
        for process in workers:
            process.kill()
        stop_tools()  # their q3map / flare / decompiler
    finally:
        shutil.rmtree(scratch, ignore_errors=True)
        write_progress()

    print('\nthis run: %d passed, %d failed, %d skipped in %.1f h' % (counts['passed'], counts['failed'], counts['skipped'], (time.time() - started) / 3600.0))
    print('logs: %s\noutput: %s' % (results, output))


if __name__ == '__main__':
    main()
