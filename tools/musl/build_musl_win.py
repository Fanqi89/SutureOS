#!/usr/bin/env python3
"""Build musl 1.2.5 as a static x86_64 libc.a on a Windows host, for SutureOS ring 3.

Why not `./configure && make`: musl's configure compiles *and runs* a test program,
which cannot work for a freestanding target on Windows. This script performs the same
steps make would (documented in tools/musl/README.md):

  1. vendored source: tools/musl/src (pristine musl 1.2.5, see README provenance)
  2. generated headers, exactly the Makefile's rules:
       obj/include/bits/alltypes.h  = sed -f tools/mkalltypes.sed \\
                                      arch/x86_64/bits/alltypes.h.in include/alltypes.h.in
       obj/include/bits/syscall.h   = arch/x86_64/bits/syscall.h.in + SYS_* aliases
       obj/src/internal/version.h   = #define VERSION "1.2.5"
  3. the libc.a object set: src/*/*.c + src/malloc/mallocng/*.c + compat/*.c, with
     src/<dir>/x86_64/*.{c,s} replacing a same-named generic file (musl's
     REPLACED_OBJS rule)
  4. archive with x86_64-elf-ar/ranlib (GNU ar; no Windows `lib.exe` involved)

The compiler is the same clang SutureOS already uses for user/lib, targeting the
freestanding x86_64-unknown-none-elf triple, -Os exactly like musl's CFLAGS_AUTO.

  py -3 tools/musl/build_musl_win.py            # build libc.a (+ a size probe)
  py -3 tools/musl/build_musl_win.py --clean    # rebuild from scratch
"""
import argparse
import glob
import os
import shutil
import subprocess
import sys
from concurrent.futures import ThreadPoolExecutor

ROOT = os.path.dirname(os.path.dirname(os.path.dirname(os.path.abspath(__file__))))
SRC = os.path.join(ROOT, 'tools', 'musl', 'src')
OUT = os.path.join(ROOT, 'build', 'musl')
GEN = os.path.join(OUT, 'gen')                 # what make calls obj/
OBJ = os.path.join(OUT, 'obj')
LIB = os.path.join(OUT, 'lib')

CLANG = os.path.join(r'C:\msys64\mingw64\bin', 'clang.exe')
LD = os.path.join(ROOT, 'tools', 'cross', 'bin', 'x86_64-elf-ld.exe')
AR = os.path.join(ROOT, 'tools', 'cross', 'bin', 'x86_64-elf-ar.exe')
RANLIB = os.path.join(ROOT, 'tools', 'cross', 'bin', 'x86_64-elf-ranlib.exe')
SED = os.path.join(r'C:\msys64', 'usr', 'bin', 'sed.exe')

ARCH = 'x86_64'

# musl's CFLAGS_ALL for this target, minus the parts that need a real Linux host.
CFLAGS = [
    '--target=x86_64-unknown-none-elf', '-c', '-std=c99', '-ffreestanding',
    '-nostdinc', '-D_XOPEN_SOURCE=700',
    '-I' + os.path.join(SRC, 'arch', ARCH),
    '-I' + os.path.join(SRC, 'arch', 'generic'),
    '-I' + os.path.join(GEN, 'src', 'internal'),
    '-I' + os.path.join(SRC, 'src', 'include'),
    '-I' + os.path.join(SRC, 'src', 'internal'),
    '-I' + os.path.join(GEN, 'include'),
    '-I' + os.path.join(SRC, 'include'),
    # musl's CFLAGS_AUTO plus the flags SutureOS' own user/lib uses (the image is a
    # flat blob linked at 0x40000000 by user/lib/user.ld).
    '-Os', '-fno-pic', '-fno-pie', '-fno-stack-protector', '-mno-red-zone',
    '-mcmodel=large', '-fno-asynchronous-unwind-tables', '-fno-unwind-tables',
    '-fvisibility=hidden', '-w',
    # NOTE: no -D_GNU_SOURCE here. musl's own build only passes -D_XOPEN_SOURCE=700;
    # defining _GNU_SOURCE globally makes include/sys/stat.h declare `struct statx`,
    # which src/stat/fstatat.c also defines locally (that pair is what broke the
    # first Windows build attempt: "redefinition of 'statx'").
]


def run(cmd, **kw):
    r = subprocess.run(cmd, capture_output=True, text=True, errors='replace', **kw)
    if r.returncode != 0:
        raise SystemExit('command failed (%d):\n  %s\n%s' %
                         (r.returncode, ' '.join(cmd[:6]) + ' ...', (r.stderr or '')[-4000:]))
    return r


def gen_headers():
    for d in (os.path.join(GEN, 'include', 'bits'), os.path.join(GEN, 'src', 'internal')):
        os.makedirs(d, exist_ok=True)

    alltypes = os.path.join(GEN, 'include', 'bits', 'alltypes.h')
    with open(alltypes, 'w', encoding='utf-8', newline='\n') as out:
        r = subprocess.run([SED, '-f', os.path.join(SRC, 'tools', 'mkalltypes.sed'),
                            os.path.join(SRC, 'arch', ARCH, 'bits', 'alltypes.h.in'),
                            os.path.join(SRC, 'include', 'alltypes.h.in')],
                           capture_output=True, text=True, errors='replace')
        if r.returncode != 0:
            raise SystemExit('mkalltypes.sed failed: ' + (r.stderr or '')[-2000:])
        out.write(r.stdout)

    syscall_in = os.path.join(SRC, 'arch', ARCH, 'bits', 'syscall.h.in')
    with open(syscall_in, encoding='utf-8', errors='replace') as fh:
        lines = fh.readlines()
    with open(os.path.join(GEN, 'include', 'bits', 'syscall.h'), 'w',
              encoding='utf-8', newline='\n') as out:
        out.writelines(lines)
        for ln in lines:
            if ln.startswith('#define __NR_'):
                out.write(ln.replace('__NR_', 'SYS_', 1))

    with open(os.path.join(SRC, 'VERSION'), encoding='ascii') as fh:
        version = fh.read().strip()
    with open(os.path.join(GEN, 'src', 'internal', 'version.h'), 'w',
              encoding='ascii', newline='\n') as out:
        out.write('#define VERSION "%s"\n' % version)
    return version


def collect_sources():
    """musl's SRC_DIRS rule: src/*/*.c, src/malloc/mallocng/*.c, compat/*.c, with
    src/<dir>/x86_64/*.{c,s} replacing the generic file of the same basename."""
    base = []
    base += glob.glob(os.path.join(SRC, 'src', '*', '*.c'))
    base += glob.glob(os.path.join(SRC, 'src', 'malloc', 'mallocng', '*.c'))
    base += glob.glob(os.path.join(SRC, 'compat', '*.c'))
    arch = []
    arch += glob.glob(os.path.join(SRC, 'src', '*', ARCH, '*.c'))
    arch += glob.glob(os.path.join(SRC, 'src', '*', ARCH, '*.s'))
    arch += glob.glob(os.path.join(SRC, 'src', 'malloc', 'mallocng', ARCH, '*.c'))
    arch += glob.glob(os.path.join(SRC, 'compat', ARCH, '*.c'))

    # Replacement is by OBJECT name, not file name: musl builds
    # src/thread/__set_thread_area.o either from the generic .c or from the x86_64
    # .s, so comparing name+extension keeps BOTH and the linker may pick the generic
    # C one. That is exactly how the first musl ring-3 run ended up calling
    # set_thread_area(205) (the i386 path) and taking a #GP on x86_64.
    def key(path):
        stem = os.path.splitext(os.path.basename(path))[0]
        return stem + '|' + os.path.dirname(path).replace(os.sep + ARCH, '')

    replaced = {key(p) for p in arch}
    chosen = [p for p in base if key(p) not in replaced]
    chosen += arch
    return sorted(set(chosen))


def obj_path(src):
    rel = os.path.relpath(src, SRC).replace(os.sep, '_')
    return os.path.join(OBJ, rel + '.o')


def compile_one(src):
    o = obj_path(src)
    os.makedirs(os.path.dirname(o), exist_ok=True)
    if os.path.exists(o) and os.path.getmtime(o) >= os.path.getmtime(src):
        return (src, None)                  # incremental: unchanged source
    cmd = [CLANG] + CFLAGS + ['-o', o, src]
    r = subprocess.run(cmd, capture_output=True, text=True, errors='replace')
    if r.returncode != 0:
        return (src, (r.stderr or '')[-1500:])
    return (src, None)


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument('--clean', action='store_true')
    ap.add_argument('--jobs', type=int, default=8)
    args = ap.parse_args()

    if args.clean and os.path.isdir(OUT):
        shutil.rmtree(OUT)
    os.makedirs(OBJ, exist_ok=True)
    os.makedirs(LIB, exist_ok=True)

    version = gen_headers()
    print('[musl] source   : %s (version %s)' % (SRC, version))
    srcs = collect_sources()
    print('[musl] sources  : %d C/asm files' % len(srcs))

    failed = []
    done = 0
    with ThreadPoolExecutor(max_workers=args.jobs) as pool:
        for src, err in pool.map(compile_one, srcs):
            done += 1
            if err:
                failed.append((src, err))
            if done % 200 == 0:
                print('[musl] compiled %d/%d' % (done, len(srcs)))
    if failed:
        print('[musl] %d file(s) failed to compile:' % len(failed))
        for rel, err in failed[:6]:
            print('  ' + os.path.relpath(rel, SRC))
        print(failed[0][1])
        return 1

    objs = [obj_path(s) for s in srcs]
    objs = [o for o in objs if os.path.exists(o)]
    out = os.path.join(LIB, 'libc.a')
    if os.path.exists(out):
        os.remove(out)
    # GNU ar with a SHORT argv: a single call with every object path exceeds the
    # Windows 32 KB CreateProcess limit (WinError 206 - that is exactly how the
    # first attempt failed). 60 files per call keeps each line well under it.
    for i in range(0, len(objs), 60):
        run([AR, 'rc', out] + objs[i:i + 60])
    run([RANLIB, out])
    size = os.path.getsize(out)
    members = len(objs)
    print('[musl] libc.a   : %s (%d bytes, %d members)' % (out, size, members))
    return 0


if __name__ == '__main__':
    sys.exit(main())
