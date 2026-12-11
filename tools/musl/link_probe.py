#!/usr/bin/env python3
"""Link a musl-static ring-3 program and report its size against the loader budget.

This is the W4 feasibility instrument: SutureOS' blob loader (kernel/syscall/ring3.c
-> user_run_blob) maps USERSPACE_CODE_PAGES = 8 pages = **32768 bytes** of code and
refuses anything larger (scripts/build.py prints the same limit), so whether musl can
run here at all is decided by the size of a linked musl program.

It links two ways so the numbers are comparable:

  crt0   : musl's own arch/x86_64/crt1.s (assumes a Linux process stack)
  shim   : user/lib/musl_crt0.S (W4's stub that *builds* a Linux stack + auxv first,
           which is what a SutureOS ring-3 blob actually needs)

  py -3 tools/musl/link_probe.py
"""
import os
import subprocess
import sys

ROOT = os.path.dirname(os.path.dirname(os.path.dirname(os.path.abspath(__file__))))
MUSL = os.path.join(ROOT, 'tools', 'musl')
SRC = os.path.join(MUSL, 'src')
OUT = os.path.join(ROOT, 'build', 'musl')
GEN = os.path.join(OUT, 'gen')
LIB = os.path.join(OUT, 'lib', 'libc.a')

CLANG = os.path.join(r'C:\msys64\mingw64\bin', 'clang.exe')
LD = os.path.join(ROOT, 'tools', 'cross', 'bin', 'x86_64-elf-ld.exe')
OBJCOPY = os.path.join(ROOT, 'tools', 'cross', 'bin', 'x86_64-elf-objcopy.exe')
NM = os.path.join(ROOT, 'tools', 'cross', 'bin', 'x86_64-elf-nm.exe')
USER_LD = os.path.join(ROOT, 'user', 'lib', 'user.ld')
BLOB_LIMIT = 8 * 4096            # USERSPACE_CODE_PAGES in kernel/syscall/userspace.h

CFLAGS = [
    '--target=x86_64-unknown-none-elf', '-c', '-std=c99', '-ffreestanding',
    '-nostdinc', '-D_XOPEN_SOURCE=700',
    '-I' + os.path.join(SRC, 'arch', 'x86_64'),
    '-I' + os.path.join(SRC, 'arch', 'generic'),
    '-I' + os.path.join(GEN, 'src', 'internal'),
    '-I' + os.path.join(SRC, 'src', 'include'),
    '-I' + os.path.join(SRC, 'src', 'internal'),
    '-I' + os.path.join(GEN, 'include'),
    '-I' + os.path.join(SRC, 'include'),
    '-Os', '-fno-pic', '-fno-pie', '-fno-stack-protector', '-mno-red-zone',
    '-mcmodel=large', '-fno-asynchronous-unwind-tables', '-fno-unwind-tables',
    '-mno-sse', '-mno-sse2',          # musl hello must not need SSE to *link*
]

HELLO_C = r'''
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

int main(void)
{
    char* p = malloc(4096);
    int n;
    if (!p) return 2;
    memset(p, 0x41, 64);
    n = printf("[musl] hello printf n=%d strlen=%d first=%c\n",
               7, (int)strlen(p), p[0]);
    free(p);
    return n > 0 ? 0 : 3;
}
'''

CRT_SRC = os.path.join(SRC, 'arch', 'x86_64', 'crt1.s')
SHIM_SRC = os.path.join(ROOT, 'user', 'lib', 'musl_crt0.S')


def run(cmd, **kw):
    r = subprocess.run(cmd, capture_output=True, text=True, errors='replace', **kw)
    if r.returncode != 0:
        raise SystemExit('command failed:\n  %s\n%s' % (' '.join(cmd[:5]), (r.stderr or '')[-2500:]))
    return r


def compile_src(src, obj, extra=None):
    run([CLANG] + CFLAGS + (extra or []) + ['-o', obj, src])


def main():
    if not os.path.exists(LIB):
        print('libc.a missing - run tools/musl/build_musl_win.py first')
        return 1
    tmp = os.path.join(OUT, 'probe')
    os.makedirs(tmp, exist_ok=True)

    hello_c = os.path.join(tmp, 'hello.c')
    with open(hello_c, 'w', encoding='utf-8', newline='\n') as fh:
        fh.write(HELLO_C)
    hello_o = os.path.join(tmp, 'hello.o')
    compile_src(hello_c, hello_o)

    results = {}
    for label, src, asm_first in (
            ('shim', SHIM_SRC, True),
            ('crt0', CRT_SRC, False)):
        obj = os.path.join(tmp, label + '.o')
        try:
            compile_src(src, obj)
        except SystemExit as exc:
            print('[musl] %s: assembly did not compile: %s' % (label, exc))
            continue
        elf = os.path.join(tmp, 'hello_%s.elf' % label)
        blob = os.path.join(tmp, 'hello_%s.bin' % label)
        objs = [obj, hello_o] if asm_first else [obj, hello_o]
        try:
            run([LD, '-T', USER_LD, '--gc-sections', '-o', elf] + objs + [LIB])
        except SystemExit as exc:
            print('[musl] %s: link failed: %s' % (label, str(exc)[:800]))
            continue
        run([OBJCOPY, '-O', 'binary', elf, blob])
        size = os.path.getsize(blob)
        results[label] = (elf, blob, size)
        print('[musl] %s: %d bytes (limit %d) -> %s' %
              (label, size, BLOB_LIMIT,
               'FITS' if size <= BLOB_LIMIT else 'TOO BIG by %d bytes' % (size - BLOB_LIMIT)))

    if 'shim' in results:
        elf = results['shim'][0]
        r = run([NM, elf])
        syms = {}
        for line in r.stdout.splitlines():
            parts = line.split()
            if len(parts) == 3 and parts[2] in ('_start', 'main', '__libc_start_main'):
                syms[parts[2]] = parts[0]
        print('[musl] shim symbols:', ', '.join('%s=%s' % (k, v) for k, v in sorted(syms.items())))
        r2 = run([NM, '--size-sort', elf])
        biggest = [ln for ln in r2.stdout.splitlines() if ln][-6:]
        print('[musl] biggest symbols:')
        for ln in biggest:
            print('   ', ln)
    return 0


if __name__ == '__main__':
    sys.exit(main())
