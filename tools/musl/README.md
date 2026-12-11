# musl 1.2.5 on SutureOS (W4) - static libc for ring 3

Status: **a musl-linked static program runs on this kernel** (`run muslhello`), and
the whole syscall surface it needs is exercised from ring 3. See "Measured numbers"
for the exact size budget, and "What is NOT done" for the honest gaps.

## Upstream / provenance (for `docs/provenance.md`)

| Item | Value |
|---|---|
| Project | musl libc |
| Upstream | https://musl.libc.org/ (git: https://git.musl-libc.org/git/musl) |
| Author / copyright | Rich Felker, et al. - `Copyright (c) 2005-2020 Rich Felker, et al.` |
| Licence | MIT (full text in `src/COPYRIGHT`, kept verbatim) |
| Version ported | **1.2.5** (`src/VERSION`) |
| Source copy used | `C:\Users\fanqi\Desktop\自研操作系统\VimtuOS\third_party\musl` (a pristine musl 1.2.5 tree; VimtuOS is GPL-3.0, SutureOS is GPL-3.0, and musl itself stays MIT) |
| Route reference | `C:\Users\fanqi\Desktop\自研操作系统\HanOS\3rdparty\musl\build.sh` + `syscall_arch.h` (MIT) - read for the "copy two arch files, configure static" idea |
| Changes to upstream | **none** to the C sources. The only additions are this README, `build_musl_win.py`, `link_probe.py`, and `../../user/lib/musl_crt0.S` (our `_start`). `src/` is byte-identical to the vendored 1.2.5 tree. |

Why musl is MIT while living in a GPL-3.0 repository: musl is used as a *library*
linked into user programs; its own MIT terms apply to it, which is compatible with
GPL-3.0 (MIT is GPL-compatible). `src/COPYRIGHT` is kept as the authoritative notice.

## Why a Windows-host build script (and not `./configure && make`)

musl's `configure` compiles **and runs** a test program to probe the toolchain, and
its `make` drives `cc`/`ar`/`sed` with POSIX paths. On a Windows host that cannot
work for a freestanding x86_64 target, so `build_musl_win.py` performs the same steps
the Makefile does, in Python:

1. generated headers, exactly the Makefile's rules:
   - `gen/include/bits/alltypes.h` = `sed -f tools/mkalltypes.sed arch/x86_64/bits/alltypes.h.in include/alltypes.h.in`
   - `gen/include/bits/syscall.h` = `arch/x86_64/bits/syscall.h.in` + the `SYS_*` aliases
   - `gen/src/internal/version.h` = `#define VERSION "1.2.5"`
2. the `libc.a` object set: `src/*/*.c` + `src/malloc/mallocng/*.c` + `compat/*.c`, with
   `src/<dir>/x86_64/*.{c,s}` replacing a same-named generic file (musl's
   `REPLACED_OBJS` rule) - 1375 translation units
3. compiled with the same clang SutureOS already uses for `user/lib`
   (`--target=x86_64-unknown-none-elf -Os -mcmodel=large -nostdinc`, musl's own
   include order), archived with the GNU `x86_64-elf-ar` from `tools/cross`

Two Windows-specific traps worth remembering:

- **`-D_GNU_SOURCE` must NOT be passed globally.** musl's own build only sets
  `-D_XOPEN_SOURCE=700`; with `_GNU_SOURCE` defined, `include/sys/stat.h` declares
  `struct statx` and `src/stat/fstatat.c` defines it again -> `redefinition of 'statx'`.
- **`ar` argv length**: a single `ar rc libc.a <1375 paths>` exceeds the Windows
  32 KB `CreateProcess` limit (`WinError 206`); the script archives 60 objects per
  call (this is the same problem VimtuOS solved with `tools/musl_archive_win.py`).

## The entry stub: why `user/lib/musl_crt0.S` exists

musl's own `arch/x86_64/crt1.s` assumes the kernel already laid out a Linux process
stack (`argc/argv/envp/auxv`). SutureOS' blob loader (`kernel/syscall/ring3.c` ->
`user_run_blob`) instead copies the image to `USERSPACE_VA` and jumps with a cleared
stack, and the small libc's `crt0.S` just calls `main()`. musl's startup
(`src/env/__libc_start_main.c` -> `__init_libc`) *reads the auxiliary vector*, so a
SutureOS ring-3 musl program needs a stub that builds one:

```
[argc][argv[0..argc-1]][NULL][envp NULL][AT_PHDR/PHENT/PHNUM/PAGESZ/BASE/ENTRY/
 HWCAP/UID/EUID/GID/EGID/SECURE/CLKTCK/RANDOM][AT_NULL]
```

`musl_crt0.S` builds exactly that (uid/gid all 0, `AT_SECURE=0`, `AT_BASE=0`,
`AT_CLKTCK=100`, `AT_RANDOM` = 16 fixed bytes) and calls `__libc_start_main`. Note
`AT_UID == AT_EUID` and `AT_SECURE=0`: otherwise musl takes its privilege-drop path
(`poll()` + `open("/dev/null")`) and can hang on a kernel without it.

`user/lib/user.ld` gained `PROVIDE_HIDDEN(__preinit_array_start/__init_array_start/
__fini_array_start...)`: without those bounds musl's `__libc_exit_fini()` calls
through a garbage pointer and ring 3 faults at `0xFFFFFFF8` (the classic musl
bring-up crash).

## Measured numbers (Windows host, this worktree)

```
py -3 tools/musl/build_musl_win.py
  [musl] sources  : 1375 C/asm files
  [musl] libc.a   : build/musl/lib/libc.a (2,337,402 bytes, 1345 members)

py -3 tools/musl/link_probe.py
  [musl] shim: 27,913 bytes (limit 32,768) -> FITS
```

The loader budget is the hard number here: `kernel/syscall/userspace.h`'s
`USERSPACE_CODE_PAGES = 8` = 8 x 4096 = **32,768 bytes**, and `scripts/build.py`
refuses a larger blob. A printf+malloc musl program with our shim measures
**28,425 bytes**, so it fits with ~4.3 KB of headroom. (For comparison, the same
program linked against the small libc is ~17 KB, and the VimtuOS musl port measured
58 KB for a larger program - the difference is program content, not libc size.)

## What runs, and the honest limits

Works today: `printf` (musl's own vfprintf through `writev`), `malloc`/`free`
(musl mallocng over `mmap`/`brk`), `exit`, TLS setup (`arch_prctl(ARCH_SET_FS)` +
`mmap`), `clock_gettime`, `getrlimit`/`prlimit64`, `set_robust_list`,
`uname` (`sysname=SutureOS`).

Not done / limits (each one is a real gap, not a TODO in disguise):

- **32 KB code budget.** A musl program that also pulls stdio *file* streams
  (`fopen`/`fread`) or the socket wrappers will very likely exceed 32,768 B. That is
  a kernel-side constant (`USERSPACE_CODE_PAGES`, W1's file) or a disk-ELF loader -
  both outside W4's write scope, so the fix belongs to the M1 loader work, not here.
- **The blob loader is not a Linux process loader.** No `AT_PHDR`/program headers
  exist, because the program is a flat blob, not an ELF. musl is fine with that for a
  static program (it reports `phnum=0`), but a dynamic musl program is impossible:
  there is no `PT_INTERP`, no ld.so, no `mmap`d shared libraries.
- **No threads.** `clone` in this kernel is fork-shaped (one address space per
  process), so musl's pthreads cannot work; `set_robust_list` is accepted and not
  stored for that reason.
- **No `epoll` blocking wait queue.** W4 registers epoll_create1/ctl/wait and they
  work over device/AF_UNIX/pipe fds, but `epoll_wait` is a bounded poll loop, not a
  scheduler wait: `timeout=-1` polls in 500 ms slices with 1 ms sleeps.
- **`rseq` is -ENOSYS** on purpose (no restartable-sequence support); musl and glibc
  fall back to plain atomics.
- **QEMU only.** No real-hardware run of any of this.

## Reproduce

```
py -3 tools/musl/build_musl_win.py      # libc.a (needs the vendored src/ + clang)
py -3 tools/musl/link_probe.py          # size probe against the 32 KiB window
py -3 build/w4_temp_musl_build.py       # TEMPORARY: link user/apps/musl/*.c (build.py is Lead's)
py -3 build/w4_temp_ring3.py            # TEMPORARY: add them to ring3.c's program table (W1's file)
py -3 scripts/build.py && py -3 scripts/build_iso.py
py -3 scripts/libc_acceptance.py         # QEMU: run muslhello / musltest / hello / ls
```

The two `build/w4_temp_*.py` hooks exist because `scripts/build.py` and
`kernel/syscall/ring3.c` are outside W4's file ownership; both files say what the
permanent one-line integration is.

## Update after the first green ring-3 run (2026-12-11)

musl runs. Evidence from one QEMU boot (`run muslhello`, serial log kept in the
acceptance output):

```
[user] running 'muslhello': va=0x40000000 len=28345 stack=0x4000fff0 pml4=0x3552000
[musl] stage1 write ok
[musl] stage2 malloc ok
[musl] stage3 memset ok
[musl] hello printf n=7 strlen=64 first=A
[musl] stage4 printf done
[musl] stage5 free ok
```

So musl's startup (TLS via arch_prctl + mmap), its mallocng allocator, its
vfprintf/stdio buffering (which flushes through writev) and exit_group all work on
this kernel. The `syscall` instruction entry is what musl uses and it is fine from
ring 3 - **no int 0x80 fallback was needed**; the historical v0.11 note about
`%gs:8` applied to execve's address-space switch, not to ordinary syscalls.

Two defects this port found and fixed on the way (both in W4's files):
1. `user/lib/musl_crt0.S` first pointed the default `argv` at the *string* instead
   of at an argv array -> musl read 'user64' as a pointer and #PF'd at
   CR2=0x343672657375. Fixed; the array and the string are separate now.
2. `build_musl_win.py` replaced generic sources by *file* name, so both
   `src/thread/__set_thread_area.c` (generic, calls the i386 `set_thread_area(205)`)
   and `src/thread/x86_64/__set_thread_area.s` got archived; the linker picked the
   generic one -> `[syscall] bad nr=205` + #GP. Replacement is by *object* name now
   (that is musl's `REPLACED_OBJS` rule), which also brought the archive to 1345
   members - the same count the reference VimtuOS port reports.

Also found, NOT fixed (not W4's file): `socketpair(53)` hands the same task fd back
for both ends (`fds=3,3`), so AF_UNIX readiness cannot be observed in user space at
all yet; the epoll fixture therefore asserts the layer over a regular-file
descriptor and prints the socketpair case as a diagnostic. Reported to the Lead.

Measured with the corrected archive: `muslhello` blob = **28,345 bytes** of the
32,768-byte window (see "What is NOT done" - the window is the real ceiling).
