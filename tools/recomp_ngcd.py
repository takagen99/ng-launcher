#!/usr/bin/env python3
"""Static recompilation of a Neo Geo game (local, from the user's own disc or cartridge set).

  recomp_ngcd.py <disc.chd|disc.cue|set.zip|game.neo> [--work DIR] [--frames N] [--passes K] [--jobs J]

Steps: 1) profile run in the interpreter (loaded program files + load addresses)
       2) per program file at its load address: 68k -> C (m68krecomp)
       3) build the translation as a game library (.so)
       4) run again with the library; collect interpreter entries and translate them
          too (feedback) until no new ones appear.

  --learn: no new training run; translate the existing profiles plus learned.txt (collected by
           the launcher during normal play), check briefly and replace game.so atomically.
           A full run also includes learned.txt, so nothing learned is lost.
Everything generated is derived from copyrighted code: it stays local.
"""
import argparse, os, re, subprocess, sys, struct, concurrent.futures as cf

ROOT = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
# Windows package: the .exe files, tools/ (this script), tcc/ (TinyCC) and the headers all in one folder.
# Generated code is built there with TinyCC as a DLL that gets the launcher's addresses at load time
# (-DNGL_HOST_TABLE, src/rt/ngl_host.h).
WIN = os.name == 'nt'
EXE = '.exe' if WIN else ''
# programs: source tree build/cmake; Windows package ROOT; installed (share/neogeo-launcher/tools): ../../bin
def _bin_dir():
    if os.environ.get('NGL_BIN_DIR'): return os.environ['NGL_BIN_DIR']
    for d in (os.path.join(ROOT, 'build/cmake'), ROOT, os.path.normpath(os.path.join(ROOT, '..', '..', 'bin'))):
        if os.path.exists(os.path.join(d, 'neogeo-launcher' + EXE)): return d
    return os.path.normpath(os.path.join(ROOT, '..', '..', 'bin'))
BIN = _bin_dir()
LAUNCHER = os.path.join(BIN, 'neogeo-launcher' + EXE)
WAIT_FLAGS = []                                  # -DNGL_WAIT_... of the set (main)
RECOMP = os.path.join(BIN, 'm68krecomp' + EXE)
# ccache: do not recompile unchanged generated C files (same object files, just faster); NGL_NO_CCACHE=1
# disables it
import shutil as _sh
if WIN:
    CC = [os.path.join(ROOT, 'tcc', 'tcc.exe')]
    try:   # a crashing helper must end with an error code, not wait for a click on a Windows error dialog
        import ctypes   # (inherited by every program started from here)
        ctypes.windll.kernel32.SetErrorMode(0x0001 | 0x0002 | 0x8000)   # FAILCRITICALERRORS|NOGPFAULTERRORBOX|NOOPENFILEERRORBOX
    except Exception:
        pass
else:
    CC = ['ccache', 'cc'] if _sh.which('ccache') and not os.environ.get('NGL_NO_CCACHE') else ['cc']
try:                              # older translators do not know --xref
    HAS_XREF = b'--xref' in open(RECOMP, 'rb').read()
except OSError:
    HAS_XREF = False
PRESSES = ['700:s', '900:s', '1000:a', '1100:s', '1200:a', '1400:a', '1600:a', '2000:a', '2400:s']

def run_launcher(a, frames, extra, seed=None):
    """Training run: key script, or random input reproducible via seed (NGL_RANDOM_INPUT)."""
    cmd = [LAUNCHER, a.disc, *a.board_args, '--no-card', '--headless', str(frames)]
    if '--recomp' not in extra: cmd.append('--interpreter')
    env = None
    if seed is None:
        for p in PRESSES: cmd += ['--press', p]
    else:
        env = dict(os.environ, NGL_RANDOM_INPUT=str(seed))
    cmd += extra
    return run_tail(cmd, env=env)

def run_tail(cmd, env=None, timeout=None, limit=1 << 20):
    """Starts cmd with stderr into a temporary file; returns only the tail (max. limit bytes).
    Prevents endless launcher output from filling memory (OOM)."""
    import tempfile
    with tempfile.TemporaryFile() as f:
        subprocess.run(cmd, stdout=subprocess.DEVNULL, stderr=f, env=env, timeout=timeout)
        size = f.seek(0, 2)
        f.seek(max(0, size - limit))
        return f.read().decode('utf-8', 'replace')

RAMCODE = set()                   # (pc, hash) of code copied into work RAM at runtime (RAM modules)

def parse_profile(path):
    loads, misses = {}, set()
    if not os.path.exists(path): return loads, misses
    for line in open(path):
        f = line.split()
        if not f: continue
        if f[0] == 'RAMCODE':
            RAMCODE.add((int(f[1], 16), f[2]))
            continue
        if f[0] == 'LOAD':
            name, off, size, h = f[1], int(f[2], 16), int(f[3], 16), f[4]
            loads[(name, off, h)] = size
        elif f[0] == 'MISS':
            misses.add(int(f[1], 16))
    return loads, misses

def module_entries(data, base, misses):
    ents = set()
    size = len(data)
    if base == 0 and size >= 0x140:             # vector table + header entries
        for v in range(2, 64):
            t = struct.unpack_from('>I', data, v * 4)[0]
            if t < size and not t & 1: ents.add(t)
        for a in (0x122, 0x128, 0x12E, 0x134, 0x13A): ents.add(a)
    for m in misses:
        if base <= m < base + size and not m & 1: ents.add(m)
    return sorted(ents)

MAX_SRC = 16 * 1000 * 1000        # bytes per generated C file (gcc -O1: ~1.1 GB memory)
GCC_MEM_FACTOR = 70               # measured: 22 MB of source -> 1.6 GB max. RSS

def mem_jobs(srcs, jobs):
    """Limit parallel compilers so that they fit into free memory (OOM protection).
    NGL_MEM_GB overrides the available memory (e.g. with MemoryMax of a service)."""
    try:
        if 'NGL_MEM_GB' in os.environ:
            avail = float(os.environ['NGL_MEM_GB']) * 1e9
        elif sys.platform == 'darwin':
            # macOS: no /proc; free + inactive pages from vm_stat approximate MemAvailable
            # (the page size is 16384 on Apple Silicon, 4096 on Intel - read it from the header)
            out = subprocess.check_output(['vm_stat'], text=True)
            m = re.search(r'page size of (\d+) bytes', out)
            psize = int(m.group(1)) if m else 4096
            kv = {l.split(':')[0].strip(): int(l.split(':')[1].strip().rstrip('.'))
                  for l in out.splitlines() if ':' in l and l.split(':')[1].strip().rstrip('.').isdigit()}
            avail = (kv.get('Pages free', 0) + kv.get('Pages inactive', 0)) * psize
        else:
            avail = next(int(l.split()[1]) * 1024 for l in open('/proc/meminfo') if l.startswith('MemAvailable:'))
        if WIN: return jobs        # TinyCC needs little memory
    except Exception:
        return jobs
    big = max((os.path.getsize(s) for s in srcs if os.path.exists(s)), default=1)
    return max(1, min(jobs, int(avail * 0.7 // (big * GCC_MEM_FACTOR))))

def run_tool(cmd):
    try:
        return subprocess.run(cmd, capture_output=True, text=True, errors='replace')
    except OSError as exc:
        raise SystemExit(f'cannot run {cmd[0]}: {exc.strerror or exc}')

def fail_tool(label, result):
    output = '\n'.join(part.strip() for part in (result.stdout, result.stderr) if part.strip())
    lines = [line.strip() for line in output.splitlines() if line.strip()]
    # Keep a useful last line for the library's Error row and retain the full diagnostic above it.
    cause = lines[-1] if lines else f'exit code {result.returncode:#x}'
    for line in lines:
        detail = re.search(r'\b(?:fatal )?error:|\bcannot find\b|\bundefined reference\b', line, re.I)
        if detail:
            cause = line[detail.start():]
            break
    summary = f'{label}: {cause[:300]}'
    raise SystemExit(f'{output}\n{summary}' if output else summary)

def build(work, mods, jobs):
    gen = os.path.join(work, 'gen')
    srcs = []
    for i, m in enumerate(mods):
        srcs += [os.path.join(gen, f'm{i}', f) for f in sorted(os.listdir(os.path.join(gen, f'm{i}'))) if f.endswith('.c')]
    with open(os.path.join(gen, 'modules.c'), 'w') as f:
        f.write('/* Generated - do not commit */\n#include "recomp_rt.h"\n')
        for i, _ in enumerate(mods):
            f.write(f'extern const ng_func_entry_t m{i}_ng_recomp_table[]; extern const size_t m{i}_ng_recomp_count;\n')
        f.write('const ngl_module_t ngl_modules[] = {\n')
        for i, m in enumerate(mods):
            f.write(f'  {{"{m["name"]}", 0x{m["base"]:06x}, 0x{m["size"]:x}, 0x{m["hash"]}u, m{i}_ng_recomp_table, &m{i}_ng_recomp_count}},\n')
        f.write('};\nconst int ngl_nmodules = %d;\n' % len(mods))
        if WIN:   # host table and name lookup for the DLL (rt/ngl_host.h)
            f.write('#include "ngl_host_impl.h"\n')
            for i, m in enumerate(mods):   # code bytes exist for RAM modules only (m68krecomp --ram)
                f.write(f'extern const uint32_t m{i}_ng_code_ranges[][2]; extern const size_t m{i}_ng_code_nranges;\n')
                if 'ram' in m: f.write(f'extern const uint8_t m{i}_ng_code_bytes[];\n')
            f.write('static const ngl_sym_t ngl_syms[] = {\n  {"ngl_modules", ngl_modules}, {"ngl_nmodules", &ngl_nmodules},\n')
            for i, m in enumerate(mods):
                f.write(f'  {{"m{i}_ng_code_ranges", m{i}_ng_code_ranges}}, {{"m{i}_ng_code_nranges", &m{i}_ng_code_nranges}},\n')
                if 'ram' in m: f.write(f'  {{"m{i}_ng_code_bytes", m{i}_ng_code_bytes}},\n')
            f.write('};\nNGL_EXPORT const void *ngl_lookup(const char *n)\n{\n'
                    '    for (size_t i = 0; i < sizeof ngl_syms / sizeof ngl_syms[0]; i++)\n'
                    '        if (!strcmp(ngl_syms[i].name, n)) return ngl_syms[i].addr;\n    return 0;\n}\n')
    srcs.append(os.path.join(gen, 'modules.c'))
    inc = ['-I', os.path.join(ROOT, 'src/rt'), '-I', os.path.join(ROOT, 'third_party/neogeorecomp/include'),
           '-I', os.path.join(ROOT, 'src')]
    hdr_time = max(os.path.getmtime(os.path.join(ROOT, h)) for h in
                   ('src/rt/neogeorecomp/bus.h', 'third_party/neogeorecomp/include/neogeorecomp/cpu.h', 'src/recomp_rt.h'))
    wf = os.path.join(work, 'wait.txt')         # objects built with other wait states are rebuilt
    if not os.path.exists(wf) or open(wf).read() != ' '.join(WAIT_FLAGS):
        hdr_time = float('inf')
    def cc(src):
        obj = src[:-2] + '.o'
        if os.path.exists(obj) and os.path.getmtime(obj) > max(os.path.getmtime(src), hdr_time): return obj
        flags = (['-w', '-DNGL_HOST_TABLE'] if WIN else ['-O1', '-pipe', '-fPIC', '-w']) + WAIT_FLAGS
        for attempt in range(3):
            if attempt == 2: serial.acquire()   # last try: one retrying compiler at a time
            try:
                r = run_tool(CC + flags + ['-c', src, '-o', obj] + inc)
            finally:
                if attempt == 2: serial.release()
            # a compiler that crashed (no message, or an exception code as exit status) is tried again;
            # a real error in the source is reported at once
            crashed = r.returncode and (not r.stderr.strip() or r.returncode < 0 or r.returncode >= 0xC0000000)
            if not crashed: break
            print(f'    compiler crashed on {os.path.basename(src)} (exit {r.returncode:#x}), retrying', flush=True)
        if r.returncode:
            fail_tool(f'compiler error in {os.path.basename(src)}', r)
        return obj
    jobs = mem_jobs(srcs, jobs)
    import threading
    serial = threading.Semaphore(1)
    with cf.ThreadPoolExecutor(jobs) as ex: objs = list(ex.map(cc, srcs))
    with open(wf, 'w') as f: f.write(' '.join(WAIT_FLAGS))
    lib = os.path.join(work, 'game.so')
    tmp = lib + '.new'               # replace atomically: a running launcher has game.so mapped
    if WIN:
        # Windows limits a command line to 32767 characters; big games have thousands of object files, so
        # TinyCC reads the list from a response file (forward slashes: backslashes would be escapes there)
        rsp = os.path.join(gen, 'objects.rsp')
        with open(rsp, 'w') as f:
            for o in objs: f.write('"' + o.replace('\\', '/') + '"\n')
        r = run_tool(CC + ['-shared', '-o', tmp, '@' + rsp])
    else:
        # macOS: ld requires every symbol at link time; a plugin resolved from the dlopen()ing host
        # (the launcher exports the runtime symbols) needs -undefined dynamic_lookup
        darwin = ['-undefined', 'dynamic_lookup'] if sys.platform == 'darwin' else []
        r = run_tool(['cc', '-shared', '-o', tmp] + darwin + objs)
    if r.returncode:
        fail_tool('linker error', r)
    if not WIN:
        sys.stdout.write(r.stdout)
        sys.stderr.write(r.stderr)
    os.replace(tmp, lib)
    try: os.remove(lib + '.load_error')   # the game's note that an earlier library could not be loaded
    except OSError: pass
    return lib

def generate(work, prg, loads, misses, a, tag):
    """Generate 68k -> C per program file; returns the module list."""
    mods = []
    for (n, off, h), size in sorted(loads.items(), key=lambda x: (x[0][1], x[0][0])):
        path = os.path.join(prg, f'{n}@{off:06x}_{h}.bin')
        if not os.path.exists(path): continue
        mods.append(dict(name=n, base=off, size=size, hash=h, path=path))
    for pc, h in sorted(RAMCODE) if HAS_XREF else []:   # RAM modules: one per snapshot, only from the entry
        path = os.path.join(prg, f'@RAM@100000_{pc:06x}_{h}.bin')
        if os.path.exists(path):
            mods.append(dict(name='@RAM', base=0x100000, size=0x10000, hash='00000000', path=path, ram=pc))
    nram = sum(1 for m in mods if 'ram' in m)
    print(f'[2.{tag}] {len(mods) - nram} program module(s), {nram} RAM module(s), {len(misses)} known interpreter entries')
    gen = os.path.join(work, 'gen')
    for i, m in enumerate(mods):
        data = open(m['path'], 'rb').read()
        out = os.path.join(gen, f'm{i}'); os.makedirs(out, exist_ok=True)
        for f in os.listdir(out): os.remove(os.path.join(out, f))
        ents = [m['ram']] if 'ram' in m else module_entries(data, m['base'], misses)
        ef = os.path.join(work, f'entries_m{i}.txt')
        open(ef, 'w').write(''.join(f'{e:06x}\n' for e in ents))
        nfiles = 8
        # BANKX...: cartridge banks at an arbitrary base (SMA/PVC) overlap in the P-ROM; with the linear
        # sweep each base would produce ~40 MB of source (also from data) - translate only from entries there
        while True:                          # keep files small: gcc needs ~70x the source size
            for f in os.listdir(out): os.remove(os.path.join(out, f))
            # Pointers from other modules. Banks share the window $200000: a pointer in bank A to $2xxxxx
            # means bank A itself. For BANKX modules (arbitrary base, SMA/PVC) therefore only pointers from
            # modules with another base (kof2000: pointers from BANK2 produced a routine over ~213000
            # instructions of data in BANKX60f800, 72 MB of source)
            xref = [x for md in mods if md is not m and 'ram' not in md
                    and not ((m['name'].startswith('BANKX') or md['name'].startswith('BANKX')) and md['base'] == m['base'])
                    for x in ('--xref', md['path'])][:128] if HAS_XREF else []
            if 'ram' in m: xref = ['--ram']
            r = subprocess.run([RECOMP, '--raw', m['path'], '--base', hex(m['base']), '--entries', ef,
                                '--prefix', f'm{i}_', '--out', out, '--files', str(nfiles)] + xref + ([] if a.fast else ['--exact'])
                               + ([] if a.no_sweep or a.fast or m['name'].startswith('BANKX') else ['--sweep']),
                               stdout=subprocess.DEVNULL, stderr=subprocess.PIPE, text=True)
            sizes = [os.path.getsize(os.path.join(out, f)) for f in os.listdir(out) if f.endswith('.c')]
            if not sizes or max(sizes) <= MAX_SRC or nfiles >= 512: break
            nfiles = min(512, max(nfiles * 2, -(-sum(sizes) // MAX_SRC) + nfiles // 2))
        if nfiles > 8: print(f'    {m["name"]}: {sum(sizes) // 1000000} MB of source, split into {nfiles} files')
        stat = [l for l in r.stderr.splitlines() if 'routines' in l]
        print(f'    {m["name"]}@{m["base"]:06x}: {stat[-1].split("] ")[-1] if stat else r.stderr.strip()[:200]}')
    return mods

def learn(a, work, prg, learned):
    """Incremental translation from what was learned (without a training run)."""
    import glob, shutil
    loads, misses = {}, set()
    for pf in sorted(glob.glob(os.path.join(work, 'profile*.txt'))) + [learned]:
        l, m = parse_profile(pf); loads.update(l); misses |= m
    if not loads: raise SystemExit('no profiles in the work directory - do a full run first')
    mods = generate(work, prg, loads, misses, a, 'L')
    print('[3.L] building game library ...')
    lib = os.path.join(work, 'game.so')
    old = lib + '.alt'
    if os.path.exists(lib): shutil.copy2(lib, old)
    build(work, mods, a.jobs)
    print('[4.L] check run ...')
    log = run_launcher(a, min(a.frames, 1200), ['--recomp', lib])
    ok = any(l.startswith('headless:') for l in log.splitlines())
    if not ok and os.path.exists(old):
        os.replace(old, lib)
        raise SystemExit('check run failed - old library restored:\n' + log[-2000:])
    if os.path.exists(old): os.remove(old)
    print('Done:', lib)

def main():
    ap = argparse.ArgumentParser()
    ap.add_argument('disc'); ap.add_argument('--work'); ap.add_argument('--frames', type=int, default=3000)
    ap.add_argument('--passes', type=int, default=3); ap.add_argument('--rebuild-only', action='store_true'); ap.add_argument('--fast', action='store_true', help='without a budget check per instruction (faster, not cycle-exact)'); ap.add_argument('--no-sweep', action='store_true', help='without the linear sweep behind function ends'); ap.add_argument('--jobs', type=int, default=os.cpu_count()); ap.add_argument('--learn', action='store_true', help='only translate what was learned (learned.txt), without a training run')
    ap.add_argument('--train-random', type=int, default=6000, metavar='N',
                    help='additional training with N frames of random input (0 = off)')
    ap.add_argument('--train-seed', type=int, default=101,
                    help='seed of the random training (deliberately not 1-4 = coverage test)')
    board = ap.add_mutually_exclusive_group()
    board.add_argument('--four-player', dest='board', action='store_const', const='--four-player')
    board.add_argument('--two-player', dest='board', action='store_const', const='--two-player')
    a = ap.parse_args()
    a.board_args = [a.board] if a.board else []
    did = subprocess.run([LAUNCHER, a.disc, *a.board_args, '--print-id'],
                         capture_output=True, text=True, check=True).stdout.strip()
    cache = os.environ.get('XDG_CACHE_HOME') or os.path.join(os.path.expanduser('~'), '.cache')
    work = a.work or os.path.join(cache, 'neogeo-launcher', 'recomp', did)
    try:
        recompile(a, work)
    finally:
        if not a.work:
            try: os.remove(os.path.join(work, '.running'))
            except FileNotFoundError: pass

def recompile(a, work):
    global WAIT_FLAGS                            # bus wait states of the set (compiled into the library, bus.h)
    w = subprocess.run([LAUNCHER, a.disc, *a.board_args, '--print-wait'], capture_output=True, text=True).stdout.split()
    if len(w) == 3:
        WAIT_FLAGS = [f'-DNGL_WAIT_ROM={int(w[0])}', f'-DNGL_WAIT_PORT={int(w[1])}', f'-DNGL_WAIT_CARD={int(w[2])}']
    prg = os.path.join(work, 'prg'); os.makedirs(prg, exist_ok=True)
    try:   # the lock of whoever started us gets our process id: the library sees whether we still run
        with open(os.path.join(work, '.running'), 'w') as f: f.write(str(os.getpid()))
    except OSError:
        pass
    prof = os.path.join(work, 'profile0.txt')
    if a.rebuild_only:   # only rebuild the library from existing generated code
        mods = []
        import ast
        for line in open(os.path.join(work, 'gen', 'modules.c')):
            m = re.match(r'\s*\{"([^"]+)", 0x([0-9a-f]+), 0x([0-9a-f]+), 0x([0-9a-f]+)u', line)
            if m: mods.append(dict(name=m.group(1), base=int(m.group(2), 16), size=int(m.group(3), 16), hash=m.group(4)))
        print('Done:', build(work, mods, a.jobs)); return
    learned = os.path.join(work, 'learned.txt')
    if a.learn:
        return learn(a, work, prg, learned)
    print('[1] profile run (interpreter) ...')
    run_launcher(a, a.frames, ['--profile', prof, '--export-prg', prg])
    loads, misses = parse_profile(prof)
    if a.train_random:   # random training: overlays that are only loaded during free play
        profr = os.path.join(work, 'profile0r.txt')
        run_launcher(a, a.train_random, ['--profile', profr, '--export-prg', prg], seed=a.train_seed)
        lr, mr = parse_profile(profr); loads.update(lr); misses |= mr
    l3, m3 = parse_profile(learned)           # what was learned in game survives every rebuild
    loads.update(l3); misses |= m3
    lib = None
    for p in range(1, a.passes + 1):
        mods = generate(work, prg, loads, misses, a, p)
        print(f'[3.{p}] building game library ...')
        lib = build(work, mods, a.jobs)
        prof = os.path.join(work, f'profile{p}.txt')
        print(f'[4.{p}] run with recompiled code ...')
        log = run_launcher(a, a.frames, ['--recomp', lib, '--profile', prof, '--export-prg', prg])
        for l in log.splitlines():
            if l.startswith('recomp:'): print('    ' + l)
        l2, m2 = parse_profile(prof)
        if a.train_random:   # random training: misses, RAM code and overlays from free play
            profr = os.path.join(work, f'profile{p}r.txt')
            logr = run_launcher(a, a.train_random, ['--recomp', lib, '--profile', profr, '--export-prg', prg],
                                seed=a.train_seed)
            for l in logr.splitlines():
                if 'cycles native' in l: print('    (random) ' + l)
            lr, mr = parse_profile(profr); l2.update(lr); m2 |= mr
        new = {m for m in m2 if any(md['base'] <= m < md['base'] + md['size'] for md in mods if 'ram' not in md)} - misses
        nram_before = sum(1 for md in mods if 'ram' in md)
        loads.update(l2)
        if not new and set(l2) <= set(loads) and len(RAMCODE) <= nram_before: break
        misses |= new
    print('Done:', lib)

if __name__ == '__main__':
    main()
