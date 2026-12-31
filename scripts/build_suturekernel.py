#!/usr/bin/env python3
"""Build the standalone SutureKernel core image and static archive.

This profile links NO graphical desktop, NO SutureOS distribution shell, NO
in-kernel applications, NO Wayland server and NO Rust GUI objects.  It DOES
link SutureKernel's own kernel terminal (kernel/term: flanterm framebuffer
terminal + CJK font + log ring) and its built-in kernel console
(kernel/core/kconsole.c), so the standalone kernel boots to a real terminal
and can take keyboard input on its own, like a Linux kernel console.

    build/kcore/libsuturekernel.a     reusable kernel objects (core + boot)
    build/suturekernel.elf            archive + built-in kernel console init task
    build/suturekernel.iso            bootable Limine image for QEMU/real tests

The default init task of the standalone image is SutureKernel's own kernel
console (kernel/core/kconsole.c): it owns the framebuffer terminal, takes
keyboard input and answers built-in kernel commands.  There is NO desktop and
NO distribution shell; distribution-only commands such as `startgui` report
"not available" instead of pretending to run.

examples/suturekernel-hello remains as an OPTIONAL adopter example: an adopter
can compile its own suturekernel_main() object and link it against the archive
(replacing the built-in init task) without editing the kernel sources.

Full SutureOS builds are still produced by scripts/build.py; this script uses a
separate build/kcore directory and never overwrites build/kernel.elf or the
release ISO.
"""
import os
import shutil
import subprocess
import sys
from pathlib import Path

ROOT = Path(os.environ.get("SUTUREOS_ROOT", Path(__file__).resolve().parent.parent))
BUILD = ROOT / "build"
KC = BUILD / "kcore"
OBJ = KC / "obj"
ARCHIVE = KC / "libsuturekernel.a"
KERNEL = BUILD / "suturekernel.elf"
ISO_OUT = BUILD / "suturekernel.iso"

CC = Path(r"C:\msys64\mingw64\bin\clang.exe")
OBJCOPY = Path(r"C:\msys64\mingw64\bin\objcopy.exe")
NASM = Path(r"C:\msys64\usr\bin\nasm.exe")
AR = ROOT / "tools" / "cross" / "bin" / "x86_64-elf-ar.exe"
RANLIB = ROOT / "tools" / "cross" / "bin" / "x86_64-elf-ranlib.exe"
LD = ROOT / "tools" / "cross" / "bin" / "x86_64-elf-ld.exe"
LIMINE = ROOT / "tools" / "limine" / "limine-binary"

APP_SRC = ROOT / "examples" / "suturekernel-hello" / "main.c"


def run(cmd, cwd=None):
    r = subprocess.run([str(x) for x in cmd], cwd=str(cwd or ROOT),
                       stdout=subprocess.PIPE, stderr=subprocess.STDOUT)
    if r.returncode != 0:
        sys.stdout.write(r.stdout.decode("utf-8", "replace"))
        raise SystemExit("command failed (%d): %s" % (r.returncode, " ".join(map(str, cmd))))
    return r.stdout.decode("utf-8", "replace")


def check_tools():
    for p in (CC, OBJCOPY, NASM, AR, RANLIB, LD, APP_SRC):
        if not p.exists():
            raise SystemExit("missing build input: %s" % p)
    if not LIMINE.exists():
        raise SystemExit("missing Limine binaries: %s" % LIMINE)
    for n in ("limine-bios.sys", "limine-bios-cd.bin", "limine-uefi-cd.bin"):
        if not (LIMINE / n).exists():
            raise SystemExit("missing Limine file: %s" % (LIMINE / n))


def core_sources():
    """Kernel core: no kernel/gui, kernel/shell, kernel/install.

    kernel/term IS part of the core (the built-in terminal), except for
    boot_banner.c which belongs to the SutureOS distribution presentation.
    """
    srcs = []
    srcs += sorted((ROOT / "boot").glob("*.S"))
    for pat in ("*.c", "*.S"):
        srcs += sorted((ROOT / "arch" / "x86_64").glob(pat))
        srcs += sorted((ROOT / "lib").glob(pat))
    for d in ("main", "mm", "interrupts", "sched", "time", "smp", "drivers",
              "fs", "vfs", "pkg", "net", "security", "syscall", "rust", "core"):
        for pat in ("*.c", "*.S"):
            srcs += sorted((ROOT / "kernel" / d).glob(pat))
    for f in ("pipe.c", "fifo.c", "memfd.c", "scm_fd.c", "unix_socket.c"):
        srcs.append(ROOT / "kernel" / "ipc" / f)
    # SutureKernel's own terminal: flanterm adapter + CJK + log ring, plus the
    # vendored flanterm renderer it wraps.  boot_banner.c is the SutureOS
    # distribution's boot banner -> not part of the core.
    for f in ("term.c", "cjk16.c", "log_ring.c"):
        srcs.append(ROOT / "kernel" / "term" / f)
    ft = ROOT / "kernel" / "term" / "flanterm"
    srcs += sorted(ft.glob("*.c"))
    for pat in ("*.c", "*.S"):
        srcs += sorted((ft / "flanterm_backends").glob(pat))
    # The AP trampoline is assembled by NASM separately (like scripts/build.py).
    return [s for s in srcs if s.is_file() and "ap_trampoline" not in str(s)
            and s.name != "boot_banner.c"]


def main():
    check_tools()
    if KC.exists():
        shutil.rmtree(KC)
    OBJ.mkdir(parents=True)

    res = run([CC, "-print-resource-dir"]).strip()
    cflags = [
        "--target=x86_64-unknown-none-elf", "-ffreestanding", "-fno-builtin",
        "-mno-red-zone", "-mno-sse", "-mno-mmx", "-mno-80387",
        "-fno-pic", "-fno-pie", "-fno-stack-protector",
        "-fno-asynchronous-unwind-tables", "-nostdinc",
        "-isystem", "%s/include" % res,
        "-I%s/include" % ROOT, "-I%s/arch/x86_64" % ROOT,
        "-I%s/kernel/interrupts" % ROOT, "-I%s/kernel/mm" % ROOT,
        "-I%s/kernel/drivers" % ROOT, "-I%s/kernel/syscall" % ROOT,
        "-I%s/kernel/sched" % ROOT, "-I%s/kernel/vfs" % ROOT,
        "-I%s/kernel/smp" % ROOT, "-I%s/kernel/fs" % ROOT,
        "-I%s/kernel/net" % ROOT, "-I%s/kernel/gui" % ROOT,
        "-I%s/kernel/pkg" % ROOT, "-I%s/kernel/security" % ROOT,
        "-I%s/kernel/ipc" % ROOT, "-I%s/kernel/shell" % ROOT,
        "-I%s/kernel/term" % ROOT, "-I%s/kernel/time" % ROOT,
        "-O2", "-g", "-Wall", "-Wextra",
        "-ffunction-sections", "-fdata-sections",
        "-DSUTUREOS_CORE_PROFILE",
    ]

    objs = []
    sources = core_sources()
    print("SutureKernel core: compiling %d sources" % len(sources))
    for src in sources:
        rel = src.relative_to(ROOT).as_posix().replace("/", "_").replace("\\", "_")
        obj = OBJ / (rel + ".o")
        run([CC, "-c"] + cflags + ["-o", obj, src])
        objs.append(obj)

    # user/init.S is the tiny embedded ring-3 program used by ring3_selftest().
    # It is one user fixture, not the desktop/shell app registry (that whole
    # table is compiled out under SUTUREOS_CORE_PROFILE).
    init_c = KC / "init.user.o"
    init_elf = KC / "init.elf"
    init_bin = KC / "init.bin"
    run([CC, "-c", "-target", "x86_64-unknown-none-elf", "-ffreestanding",
         "-fno-pic", "-fno-pie", "-mno-red-zone", "-nostdlib",
         "-o", init_c, ROOT / "user" / "init.S"])
    run([LD, "-Ttext", "0", "-e", "_start", "--oformat", "elf64-x86-64",
         "-o", init_elf, init_c])
    run([OBJCOPY, "-O", "binary", init_elf, init_bin])
    init_dir = KC / "init_blob"
    init_dir.mkdir(exist_ok=True)
    shutil.copy2(init_bin, init_dir / "init.bin")
    init_obj = OBJ / "init.bin.o"
    run([OBJCOPY, "-I", "binary", "-O", "elf64-x86-64", "-B", "i386:x86-64",
         "--rename-section", ".data=.rodata,alloc,load,readonly,data,contents",
         "init.bin", str(init_obj)], cwd=init_dir)
    objs.append(init_obj)

    # CJK bitmap font blob for the built-in terminal (same generator/format as
    # the full build: build/font_cjk.bin -> _binary_font_cjk_bin_start/end).
    font_bin = BUILD / "font_cjk.bin"
    font_gen = ROOT / "scripts" / "mkfont_cjk.py"
    if (not font_bin.exists()) or (font_bin.stat().st_mtime < font_gen.stat().st_mtime):
        run([sys.executable, font_gen])
    font_dir = KC / "font"
    font_dir.mkdir(exist_ok=True)
    shutil.copy2(font_bin, font_dir / "font_cjk.bin")
    font_obj = OBJ / "font_cjk.bin.o"
    run([OBJCOPY, "-I", "binary", "-O", "elf64-x86-64", "-B", "i386:x86-64",
         "--rename-section", ".data=.rodata,alloc,load,readonly,data,contents",
         "--redefine-sym", "_binary_font_cjk_bin_start=font_cjk_bin_start",
         "--redefine-sym", "_binary_font_cjk_bin_end=font_cjk_bin_end",
         "--redefine-sym", "_binary_font_cjk_bin_size=font_cjk_bin_size",
         "font_cjk.bin", str(font_obj)], cwd=font_dir)
    objs.append(font_obj)

    # AP trampoline (needed by smp_init on the default 2-vCPU QEMU machine).
    tp_bin = KC / "ap_trampoline.bin"
    run([NASM, "-f", "bin", ROOT / "kernel" / "smp" / "ap_trampoline.asm", "-o", tp_bin])
    tp_dir = KC / "tp"
    tp_dir.mkdir(exist_ok=True)
    shutil.copy2(tp_bin, tp_dir / "ap_trampoline.bin")
    tp_obj = tp_dir / "ap_trampoline.bin.o"
    run([OBJCOPY, "-I", "binary", "-O", "elf64-x86-64", "-B", "i386:x86-64",
         "--rename-section", ".data=.text",
         "--redefine-sym", "_binary_ap_trampoline_bin_start=ap_trampoline_bin_start",
         "--redefine-sym", "_binary_ap_trampoline_bin_end=ap_trampoline_bin_end",
         "--redefine-sym", "_binary_ap_trampoline_bin_size=ap_trampoline_bin_size",
         "ap_trampoline.bin", "ap_trampoline.bin.o"], cwd=tp_dir)
    objs.append(tp_obj)

    if ARCHIVE.exists():
        ARCHIVE.unlink()
    run([AR, "rcs", ARCHIVE] + objs)
    run([RANLIB, ARCHIVE])
    print("kernel archive: %s (%d bytes, %d objects)" % (ARCHIVE, ARCHIVE.stat().st_size, len(objs)))

    # Independent adopter init task compiled outside the kernel archive.
    app_obj = KC / "hello_app.o"
    run([CC, "-c"] + cflags + ["-o", app_obj, APP_SRC])

    # Link: boot objects are members of the archive; _start pulls boot.o,
    # boot.o/kernel_main pulls kmain.o, and kmain.o's hydration reference pulls
    # the adopter's suturekernel_main from hello_app.o.
    rsp = KC / "link.rsp"
    rsp.write_text("\n".join('"' + str(x).replace("\\", "/") + '"'
                             for x in ["--start-group", app_obj, ARCHIVE]),
                   encoding="utf-8")
    out = run([LD, "-T", ROOT / "boot" / "linker.ld", "--gc-sections",
               "-o", KERNEL, "@" + str(rsp).replace("\\", "/")])
    if out.strip():
        print(out.strip())
    print("kernel image: %s (%d bytes)" % (KERNEL, KERNEL.stat().st_size))

    build_iso()
    print("SutureKernel standalone artifacts:")
    for p in (KERNEL, ARCHIVE, ISO_OUT):
        print("  %-36s %10d bytes" % (p, p.stat().st_size))
    return 0


def build_iso():
    """Minimal bootable ISO: Limine + /boot/kernel.elf only."""
    iso_root = KC / "iso_root"
    if iso_root.exists():
        shutil.rmtree(iso_root)
    (iso_root / "boot" / "limine").mkdir(parents=True)
    (iso_root / "EFI" / "BOOT").mkdir(parents=True)
    shutil.copy2(KERNEL, iso_root / "boot" / "kernel.elf")
    for n in ("limine-bios.sys", "limine-bios-cd.bin", "limine-uefi-cd.bin"):
        shutil.copy2(LIMINE / n, iso_root / "boot" / "limine" / n)
    shutil.copy2(LIMINE / "limine-bios.sys", iso_root / "limine-bios.sys")
    (iso_root / "limine.conf").write_text(
        "timeout: 0\n"
        "serial: yes\n\n"
        "/SutureKernel standalone\n"
        "    protocol: multiboot\n"
        "    path: boot():/boot/kernel.elf\n",
        encoding="utf-8", newline="\n")
    (iso_root / "boot" / "limine" / "limine.conf").write_text(
        (iso_root / "limine.conf").read_text(encoding="utf-8"),
        encoding="utf-8", newline="\n")
    (iso_root / "EFI" / "BOOT" / "BOOTX64.EFI").write_bytes(
        (LIMINE / "limine-uefi-cd.bin").read_bytes())

    if ISO_OUT.exists():
        ISO_OUT.unlink()
    xorriso = Path(r"C:\msys64\usr\bin\xorriso.exe")
    if not xorriso.exists():
        raise SystemExit("xorriso not found: %s" % xorriso)
    p = str(iso_root.resolve()).replace("\\", "/")
    drive = p[0].lower()
    msys_path = "/%s/%s" % (drive, p[3:])
    run([xorriso, "-as", "mkisofs", "-o", ISO_OUT,
         "-b", "boot/limine/limine-bios-cd.bin", "-no-emul-boot",
         "-boot-load-size", "4", "-boot-info-table",
         "--efi-boot", "boot/limine/limine-uefi-cd.bin",
         "-efi-boot-part", "--efi-boot-image", "--protective-msdos-label",
         "-V", "SUTUREKERNEL", "-r", "-J", "-joliet-long", msys_path])
    print("core ISO: %s (%d bytes)" % (ISO_OUT, ISO_OUT.stat().st_size))


if __name__ == "__main__":
    sys.exit(main())
