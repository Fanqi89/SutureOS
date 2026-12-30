#!/usr/bin/env python3
"""Build the ring-3 desktop shell ELF (M3, v0.74).

Links the *existing* rust/suture-gui objects (extracted by scripts/build.py
into build/rust_gui/) together with user/guishell/shim.c, the user libc, the
two kernel font tables and the generated logo assets into one disk ELF at
0x40000000.  Unlike the flat blobs (<=32 KiB, embedded in the kernel) this
file lives on the system volume as /GUISHELL and is loaded by user_run_disk_elf.

Run from scripts/build.py after the Rust GUI objects exist (it is invoked
there automatically); or directly:

    py -3 scripts/build_guishell.py
"""
import subprocess
import sys
from pathlib import Path

ROOT = Path(__file__).resolve().parent.parent
BUILD = ROOT / "build"
OBJ = BUILD / "obj"
OUT = BUILD / "system_bin" / "guishell"

CC = Path(r"C:\msys64\mingw64\bin\clang.exe")


def find_ld():
    for cand in (ROOT / "tools" / "cross" / "bin" / "x86_64-elf-ld.exe",
                 Path(r"C:\Users\fanqi\AppData\Local\Temp\xb64\install\bin\x86_64-elf-ld.exe")):
        if cand.exists():
            return cand
    return None


def run(args, what):
    r = subprocess.run(args)
    if r.returncode != 0:
        print("[guishell] %s FAILED (%d)" % (what, r.returncode))
        return False
    return True


def main():
    ld = find_ld()
    if not CC.exists() or ld is None:
        print("[guishell] clang or x86_64-elf-ld missing")
        return 1
    r = subprocess.run([str(CC), "-print-resource-dir"], capture_output=True, text=True)
    if r.returncode != 0:
        print("[guishell] clang -print-resource-dir failed")
        return 1
    res = r.stdout.strip()

    OUT.parent.mkdir(parents=True, exist_ok=True)

    common = ["--target=x86_64-unknown-none-elf", "-nostdinc",
              "-isystem", res + "/include",
              "-ffreestanding", "-fno-builtin", "-mcmodel=large",
              "-fno-pic", "-fno-pie", "-fno-stack-protector", "-mno-red-zone",
              "-mno-sse", "-mno-sse2", "-mno-mmx", "-mno-avx",
              "-O2", "-std=c11", "-Wall", "-Wextra",
              "-ffunction-sections", "-fdata-sections"]

    # --- shim (uses the user libc headers) ---
    shim_o = OBJ / "guishell_shim.o"
    if not run([str(CC), "-c"] + common + ["-I" + str(ROOT / "user" / "lib"),
                                           "-o", str(shim_o),
                                           str(ROOT / "user" / "guishell" / "shim.c")],
               "shim.c compile"):
        return 1

    # --- kernel font tables (plain data + CJK binary-search lookup) ---
    font_o = OBJ / "guishell_font.o"
    cjk_o = OBJ / "guishell_cjk16.o"
    logo_o = OBJ / "guishell_logo.o"
    if not run([str(CC), "-c"] + common + ["-I" + str(ROOT / "include"),
                                           "-I" + str(ROOT / "kernel" / "drivers"),
                                           "-o", str(font_o),
                                           str(ROOT / "kernel" / "drivers" / "font.c")],
               "font.c compile"):
        return 1
    if not run([str(CC), "-c"] + common + ["-I" + str(ROOT / "include"),
                                           "-I" + str(ROOT / "kernel" / "term"),
                                           "-o", str(cjk_o),
                                           str(ROOT / "kernel" / "term" / "cjk16.c")],
               "cjk16.c compile"):
        return 1
    logo_c = ROOT / "kernel" / "gui" / "logo_assets.c"
    if not logo_c.exists():
        print("[guishell] %s missing (run scripts/build.py once)" % logo_c)
        return 1
    if not run([str(CC), "-c"] + common + ["-I" + str(ROOT / "kernel" / "gui"),
                                           "-o", str(logo_o), str(logo_c)],
               "logo_assets.c compile"):
        return 1

    # --- user libc objects (already built by build.py, same flags) ---
    lib_objs = []
    for stem in ("string.c", "stdlib.c", "stdio.c", "syscall.c", "crt0.S", "syscall.S"):
        p = OBJ / ("userlib_%s.o" % stem)
        if not p.exists():
            print("[guishell] missing %s (run scripts/build.py)" % p)
            return 1
        lib_objs.append(p)
    font_blob_o = OBJ / "font_cjk.bin.o"
    if not font_blob_o.exists():
        print("[guishell] missing %s (run scripts/build.py)" % font_blob_o)
        return 1

    # --- Rust GUI objects (everything build.py extracted from the staticlib) ---
    rust_objs = sorted((BUILD / "rust_gui").glob("*.o"))
    if not rust_objs:
        print("[guishell] no Rust GUI objects in build/rust_gui")
        return 1

    inputs = lib_objs + [shim_o, font_o, cjk_o, font_blob_o, logo_o] + rust_objs
    rsp = BUILD / "guishell.rsp"
    rsp.write_text("\n".join('"%s"' % str(p).replace("\\", "/") for p in inputs),
                   encoding="utf-8")
    if not run([str(ld), "-T", str(ROOT / "user" / "lib" / "guishell.ld"),
                "--gc-sections", "-o", str(OUT),
                "@" + str(rsp).replace("\\", "/")],
               "link"):
        return 1
    print("[guishell] built %s (%d bytes, %d objects)" %
          (OUT, OUT.stat().st_size, len(inputs)))
    return 0


if __name__ == "__main__":
    sys.exit(main())
