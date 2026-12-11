#!/usr/bin/env python3
"""SutureOS W5 fixture: generate the >1 MiB "disk ELF" test program.

The W5 gate (docs/kernel-userland-split.md §6, `scripts/elfexec_acceptance.py`)
has to prove that the kernel's *disk* ELF loader maps a real ELF with several
PT_LOAD segments into the user address space and that the bytes which arrive in
memory are the bytes that came off the disk. This script builds exactly that
program, with no libc and no crt0 (it speaks the Vimtu64 `int 0x80` ABI
directly), and then proves the artifact is correct **on the host**, so a broken
fixture can never be mistaken for a broken loader:

  * `.text`     small: `_start` computes a checksum over the data segment,
                compares it with a constant the host baked in at build time,
                and prints `[bigelf] RESULT PASS csum=0x........`;
  * `.rodata`   an 8-byte magic the program verifies (proves .rodata loaded);
  * `.data`     **1 MiB + 64 KiB of deterministic LCG bytes** (`0x110000`) -
                non-zero, in the file, so the ELF is >1 MiB and the loader
                really has to move more than a page;
  * `.bss`      64 KiB the program scans for non-zero bytes (proves the loader
                zeroed the tail of the segment, i.e. `p_memsz > p_filesz`).

Layout follows docs/kernel-abi.md §4: image base `0x40000000`, code+data must
stay below `0x41000000`. `.data` is placed at `0x40100000` so the ELF has two
separate RX and RW PT_LOAD segments (a single-segment ELF would not exercise
multi-PT_LOAD mapping).

Toolchain: the same one `scripts/build.py` uses for ring-3 programs
(`C:\\msys64\\mingw64\\bin\\clang.exe --target=x86_64-unknown-none-elf` +
`tools/cross/bin/x86_64-elf-ld.exe`). The linker script is generated into a
temporary directory by this script - `user/lib/**` belongs to another work
package and is not touched.

Usage:
    py -3 tools/mkbigelf.py               # build + host verification
    py -3 tools/mkbigelf.py --verify      # verify the existing artifact only
    py -3 tools/mkbigelf.py --keep-sources  # keep build/elf_big_src for study
"""
import argparse
import hashlib
import json
import os
import shutil
import struct
import subprocess
import sys

ROOT = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
OUT_DIR = os.path.join(ROOT, 'build', 'system_bin')
OUT_ELF = os.path.join(OUT_DIR, 'hello')
OUT_MANIFEST = os.path.join(OUT_DIR, 'hello.manifest.json')
SRC_DIR = os.path.join(ROOT, 'build', 'elf_big_src')

CLANG = r'C:\msys64\mingw64\bin\clang.exe'

# ---- address-space contract (docs/kernel-abi.md §4) ------------------------
USER_CODE_BASE = 0x40000000     # ELF image base
USER_DATA_MAX = 0x41000000      # code+data upper bound (16 MiB window)
DATA_BASE = 0x40100000          # second PT_LOAD: 1 MiB above the image base

# ---- fixture geometry -----------------------------------------------------
BIG_SIZE = 0x110000             # 1 MiB + 64 KiB of PROGBITS data (in the file)
BSS_SIZE = 0x10000              # 64 KiB of NOBITS, must read back as zero
MIN_ELF_SIZE = 1024 * 1024      # the gate's ">1 MiB ELF" requirement

# ---- deterministic data (identical in the C source and in this script) ----
LCG_SEED = 0x12345678
LCG_MUL = 1103515245
LCG_INC = 12345
LCG_SHIFT = 16                  # take bits 16..23 of the new state
LCG_MASK = 0xFF

# A second, small, deliberately NON-ADJACENT data segment (0x40300000, i.e. a
# 2 MiB hole after the big one). Two adjacent segments could be mapped by a
# loader that simply copies everything contiguously; the third segment forces the
# per-PT_LOAD vaddr mapping the W5 gate is about.
DATA2_BASE = 0x40300000
DATA2_SIZE = 0x1000
LCG2_SEED = 0x0BADF00D

# ---- guest-visible strings (the gate greps these) ------------------------
RESULT_PREFIX = '[bigelf] RESULT '
PASS_TAG = '[bigelf] RESULT PASS'


def fnv1a32(data):
    """FNV-1a (32 bit) over the data segment - the checksum the guest computes."""
    h = 0x811C9DC5
    for b in data:
        h = ((h ^ b) * 0x01000193) & 0xFFFFFFFF
    return h


def lcg_bytes(n, seed=LCG_SEED):
    x = seed
    out = bytearray(n)
    for i in range(n):
        x = (x * LCG_MUL + LCG_INC) & 0xFFFFFFFF
        out[i] = (x >> LCG_SHIFT) & LCG_MASK
    return bytes(out)


# ===========================================================================
# sources
# ===========================================================================
C_SOURCE = r"""
/* SutureOS W5 disk-ELF fixture - freestanding, no libc, no crt0.
 *
 * Linked at USER_CODE_BASE (0x40000000) with .data at 0x40100000. The program
 * checks three things the disk loader must get right, then prints one line the
 * host gate greps:
 *   1. the .rodata magic arrived intact,
 *   2. the 64 KiB .bss tail was zeroed (p_memsz > p_filesz),
 *   3. the >1 MiB .data payload arrived byte-exact (FNV-1a vs EXPECT_CSUM),
 *   4. a small .data2 payload 2 MiB higher up (its own PT_LOAD, non-adjacent)
 *      arrived byte-exact too - a loader that copies the segments contiguously
 *      instead of honouring each p_vaddr fails here,
 * and exits 0 only if all four hold.
 *
 * Syscall ABI: Vimtu64 `int 0x80` (kernel/syscall/int80.c) - write = 1
 * (fd, buf, len; at most 1024 bytes per call), exit = 2. The Linux-numbered
 * facade uses exit = 60, so `sys_exit` tries both: one of them never returns.
 */

#define BIG_SIZE 0x110000u
#define BSS_SIZE 0x10000u

extern const unsigned char big_data[];
extern const unsigned char big_data_end[];
extern const unsigned char big_data2[];
extern const unsigned char big_data2_end[];

static unsigned char bss_area[BSS_SIZE] __attribute__((used));  /* loader must zero this */
static char outbuf[320];

static const char ro_magic[8] = { 'S','U','T','R','O','D','A','T' };

static long i80(long nr, long a, long b, long c)
{
    long r;
    __asm__ __volatile__("int $0x80"
                         : "=a"(r)
                         : "a"(nr), "D"(a), "S"(b), "d"(c)
                         : "memory");
    return r;
}

static long sys_write(long fd, const void *buf, unsigned long len)
{
    return i80(1, fd, (long)buf, (long)len);
}

static void sys_exit(long code)
{
    (void)i80(2, code, 0, 0);      /* Vimtu64 own ABI */
    (void)i80(60, code, 0, 0);     /* Linux-numbered facade */
    for (;;) __asm__ __volatile__("hlt");
}

static unsigned long slen(const char *s)
{
    unsigned long n = 0;
    while (s[n]) n++;
    return n;
}

static char *put_str(char *p, const char *s)
{
    while (*s) *p++ = *s++;
    return p;
}

static char *put_hex32(char *p, unsigned int v)
{
    static const char hex[] = "0123456789abcdef";
    *p++ = '0';
    *p++ = 'x';
    for (int shift = 28; shift >= 0; shift -= 4)
        *p++ = hex[(v >> shift) & 0xFu];
    return p;
}

static char *put_udec(char *p, unsigned long v)
{
    char tmp[24];
    int n = 0;
    if (v == 0) {
        *p++ = '0';
        return p;
    }
    while (v && n < (int)sizeof(tmp)) {
        tmp[n++] = (char)('0' + (v % 10u));
        v /= 10u;
    }
    while (n > 0) *p++ = tmp[--n];
    return p;
}

static void emit(const char *s)
{
    (void)sys_write(1, s, slen(s));
}

static void emit_line(char *end)
{
    *end++ = '\n';
    *end = '\0';
    (void)sys_write(1, outbuf, (unsigned long)(end - outbuf));
}

void _start(void);

__attribute__((noreturn, section(".text.start")))
void _start(void)
{
    char *p = outbuf;
    int rodata_ok = 1;
    int bss_ok = 1;
    const unsigned char *d = big_data;
    unsigned long dlen = (unsigned long)(big_data_end - big_data);
    const unsigned char *d2 = big_data2;
    unsigned long d2len = (unsigned long)(big_data2_end - big_data2);
    unsigned int h = 0x811C9DC5u;
    unsigned int h2 = 0x811C9DC5u;
    int rc = 0;

    /* 1. .rodata: the loader must have mapped read-only data. */
    for (int i = 0; i < 8; i++) {
        if (ro_magic[i] != (char)("SUTRODAT"[i])) rodata_ok = 0;
    }

    /* 2. .bss: p_memsz > p_filesz, so the tail must read back as zero.
     * Read through a volatile pointer: a plain read of a static array that is
     * never written could be folded to "it is zero" at -O2 and the array would
     * disappear from .bss, which would make this check prove nothing. */
    volatile unsigned char *bv = bss_area;
    for (unsigned long i = 0; i < BSS_SIZE; i++) {
        if (bv[i] != 0) { bss_ok = 0; break; }
    }

    /* 3. .data: FNV-1a over the payload the loader moved from the disk. */
    for (unsigned long i = 0; i < dlen; i++) {
        h = (h ^ (unsigned int)d[i]) * 0x01000193u;
    }

    /* 4. .data2: the same over the non-adjacent second segment. */
    for (unsigned long i = 0; i < d2len; i++) {
        h2 = (h2 ^ (unsigned int)d2[i]) * 0x01000193u;
    }

    p = put_str(p, "[bigelf] data=");
    p = put_udec(p, dlen);
    p = put_str(p, " bytes d2=");
    p = put_udec(p, d2len);
    p = put_str(p, " rodata=");
    p = put_str(p, rodata_ok ? "OK" : "BAD");
    p = put_str(p, " bss=");
    p = put_str(p, bss_ok ? "OK" : "BAD");
    emit_line(p);

    p = outbuf;
    p = put_str(p, "[bigelf] RESULT ");
    if (rodata_ok && bss_ok && dlen == (unsigned long)BIG_SIZE &&
        d2len == (unsigned long)DATA2_SIZE &&
        h == (unsigned int)EXPECT_CSUM && h2 == (unsigned int)EXPECT_CSUM2) {
        p = put_str(p, "PASS csum=");
        p = put_hex32(p, h);
        p = put_str(p, " csum2=");
        p = put_hex32(p, h2);
    } else {
        p = put_str(p, "FAIL csum=");
        p = put_hex32(p, h);
        p = put_str(p, " want=");
        p = put_hex32(p, (unsigned int)EXPECT_CSUM);
        p = put_str(p, " csum2=");
        p = put_hex32(p, h2);
        p = put_str(p, " want2=");
        p = put_hex32(p, (unsigned int)EXPECT_CSUM2);
        p = put_str(p, rodata_ok ? "" : " rodata=BAD");
        p = put_str(p, bss_ok ? "" : " bss=BAD");
        p = put_str(p, dlen == (unsigned long)BIG_SIZE ? "" : " size=BAD");
        p = put_str(p, d2len == (unsigned long)DATA2_SIZE ? "" : " size2=BAD");
        rc = 1;
    }
    emit_line(p);
    emit("[bigelf] done\n");
    sys_exit(rc);
}
"""

ASM_SOURCE = r"""
/* The >1 MiB payload: PROGBITS bytes in .data so they really have to be read
 * off the disk by the loader (a runtime-generated array would prove nothing).
 * `bigdata.bin` / `bigdata2.bin` are written next to this file by
 * tools/mkbigelf.py; clang is run with this directory as its working directory,
 * which is how .incbin resolves the relative paths. */
    .section .data, "aw", @progbits
    .balign 64
    .globl big_data
big_data:
    .incbin "bigdata.bin"
    .globl big_data_end
big_data_end:
    .balign 64

/* Second, small, NON-ADJACENT payload: its own PT_LOAD at 0x40300000 so the
 * loader cannot get away with one contiguous copy of the image. */
    .section .data2, "aw", @progbits
    .balign 64
    .globl big_data2
big_data2:
    .incbin "bigdata2.bin"
    .globl big_data2_end
big_data2_end:
    .balign 64
"""

LD_SCRIPT = """/* Generated by tools/mkbigelf.py - the W5 disk-ELF fixture layout.
 *
 * Mirrors docs/kernel-abi.md §4: image base 0x40000000, everything below
 * USER_DATA_MAX 0x41000000. .data is 1 MiB aligned so the ELF carries two
 * separate PT_LOAD segments (RX code/rodata + RW data/bss) and the loader's
 * multi-segment path is what gets exercised.
 */
ENTRY(_start)
SECTIONS
{
  . = 0x%08x;
  .text : {
    *(.text.start)
    *(.text .text.*)
  }
  . = ALIGN(4096);
  .rodata : {
    *(.rodata .rodata.*)
  }
  . = ALIGN(0x100000);
  .data : {
    *(.data .data.*)
  }
  . = ALIGN(4096);
  .bss : {
    *(.bss .bss.*)
    *(COMMON)
  }
  /* Third PT_LOAD: a 2 MiB hole above .data. A loader that assumes the segments
   * are adjacent (or copies the image contiguously from the first p_vaddr) gets
   * this one wrong, which is exactly what the W5 gate must catch. */
  . = 0x%08x;
  .data2 : {
    *(.data2)
  }
  /DISCARD/ : {
    *(.comment)
    *(.note*)
    *(.eh_frame*)
  }
}
""" % (USER_CODE_BASE, DATA2_BASE)


# ===========================================================================
# build
# ===========================================================================
def find_tool(path_hint, names):
    if path_hint and os.path.exists(path_hint):
        return path_hint
    for name in names:
        cand = os.path.join(ROOT, 'tools', 'cross', 'bin', name)
        if os.path.exists(cand):
            return cand
    return None


def write_sources(src_dir):
    os.makedirs(src_dir, exist_ok=True)
    data = lcg_bytes(BIG_SIZE)
    data2 = lcg_bytes(DATA2_SIZE, LCG2_SEED)
    with open(os.path.join(src_dir, 'bigdata.bin'), 'wb') as fh:
        fh.write(data)
    with open(os.path.join(src_dir, 'bigdata2.bin'), 'wb') as fh:
        fh.write(data2)
    with open(os.path.join(src_dir, 'hello.c'), 'w', encoding='utf-8', newline='\n') as fh:
        fh.write(C_SOURCE)
    with open(os.path.join(src_dir, 'bigdata.S'), 'w', encoding='utf-8', newline='\n') as fh:
        fh.write(ASM_SOURCE)
    with open(os.path.join(src_dir, 'big.ld'), 'w', encoding='utf-8', newline='\n') as fh:
        fh.write(LD_SCRIPT)
    return data, fnv1a32(data), data2, fnv1a32(data2)


def build(src_dir, out_elf):
    if not os.path.exists(CLANG):
        print('[mkbigelf] clang not found: %s' % CLANG)
        return False
    ld = find_tool(None, ['x86_64-elf-ld.exe', 'x86_64-elf-ld'])
    if not ld:
        print('[mkbigelf] x86_64-elf-ld not found under %s/tools/cross/bin'
              % ROOT)
        return False

    data, csum, data2, csum2 = write_sources(src_dir)
    os.makedirs(os.path.dirname(out_elf), exist_ok=True)

    cflags = [
        '--target=x86_64-unknown-none-elf',
        '-nostdinc', '-ffreestanding', '-nostdlib', '-fno-builtin',
        '-fno-pic', '-fno-pie', '-fno-stack-protector', '-mno-red-zone',
        '-mno-sse', '-mno-sse2', '-mno-mmx', '-mno-80387', '-mno-avx',
        '-O2', '-std=c11', '-Wall', '-Wextra',
        '-DEXPECT_CSUM=0x%08xu' % csum,
        '-DEXPECT_CSUM2=0x%08xu' % csum2,
        '-DDATA2_SIZE=0x%xu' % DATA2_SIZE,
    ]
    # -z noexecstack: without it ld emits PT_GNU_STACK with RWE, which
    # contradicts the W^X rule in docs/kernel-userland-split.md §3 (the kernel
    # supplies its own NX stack, so RWE is wrong to advertise).
    def link_cmd(out):
        return [ld, '-T', 'big.ld', '-z', 'noexecstack', '-o', out,
                'hello.o', 'bigdata.o']

    steps = [
        ([CLANG, '-c'] + cflags + ['-o', 'hello.o', 'hello.c'], 'compile hello.c'),
        ([CLANG, '-c', '--target=x86_64-unknown-none-elf', '-o', 'bigdata.o',
          'bigdata.S'], 'assemble bigdata.S (.incbin bigdata.bin)'),
        # link straight to the final path: the artifact name is exactly "hello"
        (link_cmd(out_elf), 'link (x86_64-elf-ld -T big.ld -z noexecstack)'),
    ]

    for cmd, what in steps:
        r = subprocess.run(cmd, cwd=src_dir, capture_output=True, text=True)
        if r.returncode != 0:
            print('[mkbigelf] %s FAILED' % what)
            print(r.stdout)
            print(r.stderr)
            return False
    # the build must be reproducible: a second link of the same objects must be
    # byte-identical, otherwise the gate's sha256 assertions would be useless.
    first = open(out_elf, 'rb').read()
    r = subprocess.run(link_cmd(os.path.join(src_dir, 'hello_repro')),
                       cwd=src_dir, capture_output=True, text=True)
    if r.returncode != 0:
        print('[mkbigelf] WARNING: reproducibility re-link failed: %s'
              % (r.stderr.strip() or r.stdout.strip()))
    else:
        again = open(os.path.join(src_dir, 'hello_repro'), 'rb').read()
        if again != first:
            diff = next((i for i in range(min(len(again), len(first)))
                         if again[i] != first[i]), -1)
            print('[mkbigelf] WARNING: link is not reproducible (first difference '
                  'at byte %d)' % diff)
    print('[mkbigelf] built %s (%d bytes, data=%d csum=0x%08x, d2=%d csum2=0x%08x)'
          % (out_elf, len(first), len(data), csum, len(data2), csum2))
    return True


# ===========================================================================
# host verification - independent ELF parse, shares no code with the loader
# ===========================================================================
def parse_elf(raw):
    if len(raw) < 64 or raw[:4] != b'\x7fELF':
        raise ValueError('not an ELF file (magic mismatch)')
    ei_class, ei_data = raw[4], raw[5]
    e_type, e_machine = struct.unpack_from('<HH', raw, 16)
    e_version = struct.unpack_from('<I', raw, 20)[0]
    e_entry = struct.unpack_from('<Q', raw, 24)[0]
    e_phoff = struct.unpack_from('<Q', raw, 32)[0]
    e_shoff = struct.unpack_from('<Q', raw, 40)[0]
    e_ehsize, e_phentsize, e_phnum = struct.unpack_from('<HHH', raw, 52)
    phdrs = []
    for i in range(e_phnum):
        off = e_phoff + i * e_phentsize
        if off + 56 > len(raw):
            raise ValueError('program header %d is outside the file' % i)
        (p_type, p_flags, p_offset, p_vaddr, p_paddr, p_filesz, p_memsz,
         p_align) = struct.unpack_from('<IIQQQQQQ', raw, off)
        phdrs.append({
            'type': p_type, 'flags': p_flags, 'offset': p_offset,
            'vaddr': p_vaddr, 'paddr': p_paddr, 'filesz': p_filesz,
            'memsz': p_memsz, 'align': p_align,
        })
    return {
        'class': ei_class, 'data': ei_data, 'type': e_type,
        'machine': e_machine, 'version': e_version, 'entry': e_entry,
        'phoff': e_phoff, 'shoff': e_shoff, 'ehsize': e_ehsize,
        'phentsize': e_phentsize, 'phnum': e_phnum, 'phdrs': phdrs,
        'size': len(raw),
    }


PT_LOAD = 1
PT_INTERP = 3
PT_DYNAMIC = 2
PT_GNU_STACK = 0x6474E551
PF_X = 1
PF_W = 2
PF_R = 4


def verify(elf_path=OUT_ELF, manifest_path=OUT_MANIFEST):
    """Independent host-side proof that the fixture is what the gate needs.

    Every check is derived from the ELF bytes and from the LCG definition in
    this file - the manifest is only cross-checked, never trusted."""
    checks = []

    def check(name, cond, detail=''):
        checks.append((name, bool(cond), detail))

    if not os.path.exists(elf_path):
        check('artifact exists (%s)' % elf_path, False)
        return checks, {}
    raw = open(elf_path, 'rb').read()
    try:
        elf = parse_elf(raw)
    except ValueError as e:
        check('ELF parses', False, str(e))
        return checks, {}

    loads = [p for p in elf['phdrs'] if p['type'] == PT_LOAD]
    exec_loads = [p for p in loads if p['flags'] & PF_X]
    rw_loads = [p for p in loads if (p['flags'] & PF_W) and not (p['flags'] & PF_X)]

    check('ELF magic/class is ELF64', elf['class'] == 2, str(elf['class']))
    check('ELF is little-endian', elf['data'] == 1, str(elf['data']))
    check('ELF type is ET_EXEC', elf['type'] == 2, str(elf['type']))
    check('machine is EM_X86_64 (62)', elf['machine'] == 62, str(elf['machine']))
    check('file is >1 MiB (%d bytes)' % elf['size'], elf['size'] > MIN_ELF_SIZE,
          str(elf['size']))
    check('entry is inside the user image window 0x40000000..0x41000000',
          USER_CODE_BASE <= elf['entry'] < USER_DATA_MAX, '0x%x' % elf['entry'])
    check('entry is USER_CODE_BASE (0x40000000)',
          elf['entry'] == USER_CODE_BASE, '0x%x' % elf['entry'])
    check('entry is inside an executable PT_LOAD',
          any(p['vaddr'] <= elf['entry'] < p['vaddr'] + p['filesz']
              for p in exec_loads), '0x%x' % elf['entry'])
    check('at least 2 PT_LOAD segments (multi-segment mapping)', len(loads) >= 2,
          str(len(loads)))
    check('one RX (code/rodata) PT_LOAD', len(exec_loads) >= 1, str(len(exec_loads)))
    check('one RW (data/bss) PT_LOAD', len(rw_loads) >= 1, str(len(rw_loads)))
    check('no PT_INTERP (static executable, no dynamic loader)',
          not any(p['type'] == PT_INTERP for p in elf['phdrs']))
    check('no PT_DYNAMIC (nothing to relocate at load time)',
          not any(p['type'] == PT_DYNAMIC for p in elf['phdrs']))
    gnu_stack = [p for p in elf['phdrs'] if p['type'] == PT_GNU_STACK]
    check('PT_GNU_STACK (if present) is not executable (W^X)',
          all(not (p['flags'] & PF_X) for p in gnu_stack),
          ','.join('flags=%d' % p['flags'] for p in gnu_stack) or 'absent')
    check('all PT_LOAD vaddrs are page aligned',
          all(p['vaddr'] % 4096 == 0 for p in loads),
          ','.join('0x%x' % p['vaddr'] for p in loads))
    check('all PT_LOAD segments fit below USER_DATA_MAX 0x41000000',
          all(p['vaddr'] + p['memsz'] <= USER_DATA_MAX for p in loads),
          ','.join('0x%x' % (p['vaddr'] + p['memsz']) for p in loads))
    check('PT_LOAD segments do not overlap',
          all(loads[i]['vaddr'] + loads[i]['memsz'] <= loads[i + 1]['vaddr']
              for i in range(len(loads) - 1)))

    # ---- the data segment: >=1 MiB, PROGBITS, byte-exact LCG payload ----
    expect = lcg_bytes(BIG_SIZE)
    csum = fnv1a32(expect)
    expect2 = lcg_bytes(DATA2_SIZE, LCG2_SEED)
    csum2 = fnv1a32(expect2)
    data_seg = max(loads, key=lambda p: p['filesz'])
    check('largest PT_LOAD is the >1 MiB data segment (filesz >= 1 MiB)',
          data_seg['filesz'] >= MIN_ELF_SIZE,
          'filesz=%d' % data_seg['filesz'])
    check('data segment filesz is exactly the payload size (%d)' % BIG_SIZE,
          data_seg['filesz'] == BIG_SIZE, '%d != %d' % (data_seg['filesz'], BIG_SIZE))
    check('data segment is in the RW (non-executable) mapping',
          data_seg['flags'] & PF_W and not data_seg['flags'] & PF_X,
          'flags=0x%x' % data_seg['flags'])
    seg_end = data_seg['offset'] + data_seg['filesz']
    check('data segment bytes are inside the file', seg_end <= len(raw),
          'end=%d size=%d' % (seg_end, len(raw)))
    seg = raw[data_seg['offset']:seg_end]
    check('data segment contains the exact LCG payload (%d bytes)' % BIG_SIZE,
          seg[:BIG_SIZE] == expect,
          'first mismatch at %r' % next((i for i in range(min(len(seg), BIG_SIZE))
                                         if seg[i] != expect[i]), 'none'))
    check('data segment payload sha256 matches the recomputed LCG bytes',
          hashlib.sha256(seg[:BIG_SIZE]).hexdigest() ==
          hashlib.sha256(expect).hexdigest())
    check('the payload is really non-zero (not a BSS-style hole)',
          len(set(expect[:65536])) > 200 and any(expect[:64]),
          '%d distinct byte values in the first 64 KiB' % len(set(expect[:65536])))
    check('data segment lies at DATA_BASE 0x40100000',
          data_seg['vaddr'] == DATA_BASE, '0x%x' % data_seg['vaddr'])

    # ---- the second, non-adjacent data segment (its own PT_LOAD) ----
    # (`text_bytes` - the bytes of every executable PT_LOAD - is what the baked
    # checksum constants are searched in; computed here so both segment blocks
    # can use it.)
    text_bytes = b''.join(raw[p['offset']:p['offset'] + p['filesz']]
                          for p in exec_loads)
    check('the ELF has a third PT_LOAD segment (non-adjacent data2)',
          len(loads) >= 3, str(len(loads)))
    d2_seg = next((p for p in loads if p['vaddr'] == DATA2_BASE), None)
    check('a PT_LOAD is mapped at DATA2_BASE 0x%08x' % DATA2_BASE,
          d2_seg is not None,
          ','.join('0x%x' % p['vaddr'] for p in loads))
    if d2_seg is not None:
        d2 = raw[d2_seg['offset']:d2_seg['offset'] + d2_seg['filesz']]
        check('data2 segment filesz is exactly %d' % DATA2_SIZE,
              d2_seg['filesz'] == DATA2_SIZE, str(d2_seg['filesz']))
        check('data2 segment carries the exact LCG(seed2) payload',
              d2[:DATA2_SIZE] == expect2,
              'first mismatch at %r' % next(
                  (i for i in range(min(len(d2), DATA2_SIZE))
                   if d2[i] != expect2[i]), 'none'))
        csum2_baked = struct.pack('<I', csum2) in text_bytes
        check('the expected data2 csum 0x%08x is baked into .text' % csum2,
              csum2_baked, 'not found')
        # the fixture must be a REAL gap: if the loader copied segments
        # contiguously this would catch it (the hole is ~896 KiB: .data ends at
        # 0x40220140 and .data2 starts at 0x40300000)
        gap = d2_seg['vaddr'] - (data_seg['vaddr'] + data_seg['memsz'])
        check('data2 is separated from the big data segment by a real gap '
              '(>= 512 KiB)', gap >= 512 * 1024, 'gap=%d bytes' % gap)
        check('data2 occupies its own file range (not appended to .data)',
              d2_seg['offset'] >= seg_end,
              'data2 offset=%d, data end=%d' % (d2_seg['offset'], seg_end))

    # ---- BSS: a PT_LOAD whose memsz exceeds filesz ----
    bss_seg = max(loads, key=lambda p: p['memsz'] - p['filesz'])
    check('a PT_LOAD has memsz > filesz (BSS must be zeroed by the loader)',
          bss_seg['memsz'] > bss_seg['filesz'],
          'memsz=%d filesz=%d' % (bss_seg['memsz'], bss_seg['filesz']))
    check('BSS tail is at least 64 KiB', bss_seg['memsz'] - bss_seg['filesz'] >= BSS_SIZE,
          str(bss_seg['memsz'] - bss_seg['filesz']))

    # ---- the checksum baked into .text must be the host's expectation ----
    want = struct.pack('<I', csum)
    check('the expected csum 0x%08x is baked into the executable segment' % csum,
          want in text_bytes, 'not found')

    # ---- manifest cross-check (never trusted, only compared) ----
    if manifest_path is None:
        pass                                    # first pass: manifest not written yet
    elif os.path.exists(manifest_path):
        try:
            man = json.load(open(manifest_path, encoding='utf-8'))
        except (OSError, ValueError) as e:
            check('manifest parses', False, repr(e))
            man = {}
        else:
            check('manifest size matches the artifact', man.get('size') == len(raw),
                  '%r vs %d' % (man.get('size'), len(raw)))
            check('manifest sha256 matches the artifact',
                  man.get('sha256') == hashlib.sha256(raw).hexdigest())
            check('manifest csum matches the host recomputation',
                  man.get('data_csum') == '0x%08x' % csum,
                  '%r vs 0x%08x' % (man.get('data_csum'), csum))
            check('manifest data size matches', man.get('data_size') == BIG_SIZE,
                  str(man.get('data_size')))
            check('manifest data2 size/csum match',
                  man.get('data2_size') == DATA2_SIZE and
                  man.get('data2_csum') == '0x%08x' % csum2,
                  '%r / %r' % (man.get('data2_size'), man.get('data2_csum')))
            check('manifest result_line names both checksums',
                  man.get('result_line') ==
                  '%s csum=0x%08x csum2=0x%08x' % (PASS_TAG, csum, csum2),
                  str(man.get('result_line')))
            check('manifest entry matches e_entry',
                  man.get('entry') == '0x%x' % elf['entry'])
    else:
        check('manifest exists (%s)' % manifest_path, False, 'run without --verify first')

    info = {
        'size': elf['size'],
        'sha256': hashlib.sha256(raw).hexdigest(),
        'entry': '0x%x' % elf['entry'],
        'data_size': BIG_SIZE,
        'data_csum': '0x%08x' % csum,
        'data_sha256': hashlib.sha256(expect).hexdigest(),
        'data2_size': DATA2_SIZE,
        'data2_csum': '0x%08x' % csum2,
        'data2_sha256': hashlib.sha256(expect2).hexdigest(),
        'data2_vaddr': '0x%x' % DATA2_BASE,
        'segments': [{'index': i, 'type': p['type'], 'flags': p['flags'],
                      'offset': p['offset'], 'vaddr': '0x%x' % p['vaddr'],
                      'filesz': p['filesz'], 'memsz': p['memsz']}
                     for i, p in enumerate(elf['phdrs'])],
        'loads': len(loads),
        'lcg': {'seed': LCG_SEED, 'mul': LCG_MUL, 'inc': LCG_INC,
                'shift': LCG_SHIFT, 'mask': LCG_MASK},
        'lcg2': {'seed': LCG2_SEED, 'mul': LCG_MUL, 'inc': LCG_INC,
                 'shift': LCG_SHIFT, 'mask': LCG_MASK},
        'checksum': 'fnv1a32 over the %d-byte data segment' % BIG_SIZE,
        'result_line': '%s csum=0x%08x csum2=0x%08x'
                       % (PASS_TAG, csum, csum2),
    }
    return checks, info


def report(checks, title):
    failed = [c for c in checks if not c[1]]
    for name, ok, detail in checks:
        if not ok:
            print('  [FAIL] %s%s' % (name, (' (%s)' % detail) if detail else ''))
    print('[bigelf] checks=%d ok=%d fail=%d'
          % (len(checks), len(checks) - len(failed), len(failed)))
    print('[bigelf] RESULT:', 'PASS' if not failed else 'FAIL')
    return 0 if not failed else 1


def write_manifest(info):
    os.makedirs(os.path.dirname(OUT_MANIFEST), exist_ok=True)
    with open(OUT_MANIFEST, 'w', encoding='utf-8', newline='\n') as fh:
        json.dump(info, fh, indent=2, sort_keys=True)
        fh.write('\n')


def main():
    ap = argparse.ArgumentParser(description='build/verify the W5 >1 MiB disk-ELF fixture')
    ap.add_argument('--verify', action='store_true',
                    help='verify the existing artifact instead of rebuilding it')
    ap.add_argument('--keep-sources', action='store_true',
                    help='keep build/elf_big_src (sources + payload + linker script)')
    ap.add_argument('--out', default=OUT_ELF)
    ap.add_argument('--json', action='store_true', help='print the manifest JSON')
    args = ap.parse_args()

    if not args.verify:
        if not build(SRC_DIR, args.out):
            return 1
        # Pass 1: verify the artifact on its own (no manifest yet). The manifest
        # is written only after every check passed, so a consumer can never read
        # a manifest describing a bad ELF.
        pre_checks, info = verify(args.out, None)
        if all(c[1] for c in pre_checks):
            write_manifest(info)
            checks, info = verify(args.out, OUT_MANIFEST)   # pass 2: with manifest
        else:
            checks = pre_checks
        if not args.keep_sources:
            shutil.rmtree(SRC_DIR, ignore_errors=True)
    else:
        checks, info = verify(args.out, OUT_MANIFEST)

    if info and not args.verify:
        print('[bigelf] entry=%(entry)s loads=%(loads)d data=%(data_size)d '
              'csum=%(data_csum)s' % info)
        for seg in info['segments']:
            if seg['type'] == PT_LOAD:
                print('  PT_LOAD vaddr=%(vaddr)s filesz=%(filesz)d '
                      'memsz=%(memsz)d flags=%(flags)d' % seg)
    if args.json and info:
        print(json.dumps(info, indent=2, sort_keys=True))
    return report(checks, 'bigelf')


if __name__ == '__main__':
    sys.exit(main())
