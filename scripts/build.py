#!/usr/bin/env python3
# StitchOS (缝合怪系统) build script - Python version (handles Unicode paths)
import os
import subprocess
import sys
from pathlib import Path

# ROOT follows the script, so a git worktree / CI checkout builds its own
# sources into its own build/ dir. SUTUREOS_ROOT overrides it explicitly.
_here = Path(__file__).resolve().parent.parent
ROOT = Path(os.environ.get("SUTUREOS_ROOT", _here))
CC = Path(r"C:\msys64\mingw64\bin\clang.exe")
OBJCOPY = Path(r"C:\msys64\mingw64\bin\objcopy.exe")
NASM = Path(r"C:\msys64\usr\bin\nasm.exe")
LD_CANDIDATES = [
    ROOT / "tools" / "cross" / "bin" / "x86_64-elf-ld.exe",
    Path(r"C:\Users\fanqi\AppData\Local\Temp\xb64\install\bin\x86_64-elf-ld.exe"),
]
BUILD = ROOT / "build"
OBJ = BUILD / "obj"

def main():
    # Check clang
    if not CC.exists():
        print(f"clang not found: {CC}")
        return 1
    
    # Find linker
    LD = None
    for cand in LD_CANDIDATES:
        if cand.exists():
            LD = cand
            break
    if not LD:
        print("x86_64-elf-ld not found. Run scripts/fetch-toolchain first.")
        return 1
    
    if not NASM.exists():
        print(f"nasm not found: {NASM}")
        return 1
    
    if not OBJCOPY.exists():
        print(f"objcopy not found: {OBJCOPY}")
        return 1
    
    # Create directories
    if OBJ.exists():
        import shutil
        shutil.rmtree(OBJ)
    OBJ.mkdir(parents=True)
    
    # Get clang resource directory
    result = subprocess.run([str(CC), "-print-resource-dir"], capture_output=True, text=True)
    if result.returncode != 0:
        print("Failed to get clang resource dir")
        return 1
    resource_dir = result.stdout.strip()
    
    # Compiler flags
    cflags = [
        "--target=x86_64-unknown-none-elf",
        "-ffreestanding", "-fno-builtin",
        "-mno-red-zone", "-mno-sse", "-mno-mmx", "-mno-80387",
        "-fno-pic", "-fno-pie", "-fno-stack-protector", "-fno-asynchronous-unwind-tables",
        "-nostdinc", "-isystem", f"{resource_dir}/include",
        f"-I{ROOT}/include",
        f"-I{ROOT}/arch/x86_64",
        f"-I{ROOT}/kernel/interrupts",
        f"-I{ROOT}/kernel/mm",
        f"-I{ROOT}/kernel/drivers",
        f"-I{ROOT}/kernel/syscall",
        f"-I{ROOT}/kernel/sched",
        f"-I{ROOT}/kernel/vfs",
        f"-I{ROOT}/kernel/smp",
        f"-I{ROOT}/kernel/fs",
        f"-I{ROOT}/kernel/fs",
        f"-I{ROOT}/kernel/net",
        f"-I{ROOT}/kernel/gui",
        f"-I{ROOT}/kernel/syscall",
        f"-I{ROOT}/kernel/pkg",
        f"-I{ROOT}/kernel/security",   # userdb / creds / sudoers / sudo
        f"-I{ROOT}/kernel/ipc",        # pipe/fifo
        f"-I{ROOT}/kernel/shell",      # shell_process_line (sudo re-dispatch)
        f"-I{ROOT}/kernel/term",
        f"-I{ROOT}/kernel/time",       # generic time-source registry
        "-O2", "-g", "-Wall", "-Wextra"
    ]
    
    # ---- 1b. Build the ring-3 user program (user/init.S) ----
    # It is a flat image linked at 0 so it can be copied to any page-aligned
    # PMM page and entered by el0_enter_user_saved(). No libc, no relocations.
    user_obj = None
    user_src = ROOT / "user" / "init.S"
    if not user_src.exists():
        print(f"ring-3 user program missing: {user_src}")
        return 1
    user_elf = BUILD / "init.elf"
    user_bin = BUILD / "init.bin"
    user_c = OBJ / "init.user.o"
    print(f"Building ring-3 user program: {user_src}")
    r = subprocess.run([str(CC), "-c", "-target", "x86_64-unknown-none-elf",
                        "-ffreestanding", "-fno-pic", "-fno-pie",
                        "-mno-red-zone", "-nostdlib", "-o", str(user_c), str(user_src)])
    if r.returncode != 0:
        print("ring-3 user program failed to compile")
        return 1
    r = subprocess.run([str(LD), "-Ttext", "0", "-e", "_start", "--oformat", "elf64-x86-64",
                        "-o", str(user_elf), str(user_c)])
    if r.returncode != 0:
        print("ring-3 user program failed to link")
        return 1
    r = subprocess.run([str(OBJCOPY), "-O", "binary", str(user_elf), str(user_bin)])
    if r.returncode != 0:
        print("ring-3 user program binary extraction failed")
        return 1
    print(f"ring-3 user blob: {user_bin} ({user_bin.stat().st_size} bytes)")

    # binary -> object with stable C symbol names
    import tempfile, shutil
    tdir = Path(tempfile.gettempdir()) / "sutureos_user"
    tdir.mkdir(parents=True, exist_ok=True)
    shutil.copy2(str(user_bin), str(tdir / "init.bin"))
    user_obj = OBJ / "init.bin.o"
    r = subprocess.run([str(OBJCOPY), "-I", "binary", "-O", "elf64-x86-64",
                        "-B", "i386:x86-64",
                        "--rename-section", ".data=.rodata,alloc,load,readonly,data,contents",
                        "--redefine-sym", "_binary_init_bin_start=init_blob_start",
                        "--redefine-sym", "_binary_init_bin_end=init_blob_end",
                        "--redefine-sym", "_binary_init_bin_size=init_blob_size",
                        "init.bin", "init.bin.o"], cwd=str(tdir))
    if r.returncode != 0:
        print("objcopy failed for the ring-3 user blob")
        return 1
    shutil.copy2(str(tdir / "init.bin.o"), str(user_obj))
    r = subprocess.run([str(OBJCOPY),
                        "--redefine-sym", "init_blob_start=_binary_init_bin_start",
                        "--redefine-sym", "init_blob_end=_binary_init_bin_end",
                        "--redefine-sym", "init_blob_size=_binary_init_bin_size",
                        str(user_obj)])
    if r.returncode != 0:
        print("objcopy rename failed for the ring-3 user blob")
        return 1

    # ---- 1c. Ported ring-3 userland (user/lib + user/apps) ----
    # VimtuOS' minimal libc, ported nearly verbatim: real printf/malloc/string
    # over the int 0x80 own ABI (kernel/syscall/int80.c). Programs are linked at
    # USER_VA_BASE (user/lib/user.ld) into flat blobs like the AP trampoline.
    user_embed_objs = []
    import tempfile, shutil
    USER_VA_BASE = 0x40000000
    uflags = ["--target=x86_64-unknown-none-elf", "-nostdinc", f"-I{ROOT / 'user' / 'lib'}",
              "-ffreestanding", "-nostdlib", "-fno-builtin", "-mcmodel=large",
              "-fno-pic", "-fno-pie", "-fno-stack-protector", "-mno-red-zone",
              "-mno-sse", "-mno-sse2", "-mno-mmx", "-mno-avx", "-O2", "-std=c11",
              "-Wall", "-Wextra", "-ffunction-sections", "-fdata-sections"]
    ulib_srcs = ["string.c", "stdlib.c", "stdio.c", "syscall.c"]
    ulib_objs = []
    for src in ulib_srcs:
        obj = OBJ / f"userlib_{src}.o"
        r = subprocess.run([str(CC), "-c"] + uflags + ["-o", str(obj),
                             str(ROOT / "user" / "lib" / src)])
        if r.returncode != 0:
            print(f"userland libc failed to compile: {src}")
            return 1
        ulib_objs.append(str(obj))
    for src in ["crt0.S", "syscall.S"]:
        obj = OBJ / f"userlib_{src}.o"
        r = subprocess.run([str(CC), "-c"] + uflags + ["-o", str(obj),
                             str(ROOT / "user" / "lib" / src)])
        if r.returncode != 0:
            print(f"userland runtime failed to compile: {src}")
            return 1
        ulib_objs.append(str(obj))

    render = OBJ / "user_render.ld"
    shutil.copy2(str(ROOT / "user" / "lib" / "user.ld"), str(render))

    apps = sorted((ROOT / "user" / "apps").glob("*.c"))
    if not apps:
        print("no ring-3 user programs in user/apps")
        return 1
    tdir = Path(tempfile.gettempdir()) / "sutureos_userprog"
    tdir.mkdir(parents=True, exist_ok=True)
    for app in apps:
        name = app.stem
        aobj = OBJ / f"userapp_{name}.o"
        r = subprocess.run([str(CC), "-c"] + uflags + ["-o", str(aobj), str(app)])
        if r.returncode != 0:
            print(f"user program failed to compile: {name}")
            return 1
        elf = BUILD / f"user_{name}.elf"
        binf = BUILD / f"user_{name}.bin"
        # GNU ld: lld in MSYS2 does not accept -T here
        r = subprocess.run([str(LD), "-T", str(render), "--gc-sections",
                            "-o", str(elf)] + ulib_objs + [str(aobj)])
        if r.returncode != 0:
            print(f"user program failed to link: {name}")
            return 1
        r = subprocess.run([str(OBJCOPY), "-O", "binary", str(elf), str(binf)])
        if r.returncode != 0:
            print(f"user program blob extraction failed: {name}")
            return 1
        size = binf.stat().st_size
        print(f"ring-3 program '{name}': {size} bytes (limit 32768)")
        if size > 8 * 4096:
            print(f"user program '{name}' is too large for the 8-page load window")
            return 1
        shutil.copy2(str(binf), str(tdir / "prog.bin"))
        eobj = OBJ / f"userblob_{name}.o"
        r = subprocess.run([str(OBJCOPY), "-I", "binary", "-O", "elf64-x86-64",
                            "-B", "i386:x86-64",
                            "--rename-section", ".data=.rodata,alloc,load,readonly,data,contents",
                            f"--redefine-sym", f"_binary_prog_bin_start=_binary_{name}_bin_start",
                            f"--redefine-sym", f"_binary_prog_bin_end=_binary_{name}_bin_end",
                            f"--redefine-sym", f"_binary_prog_bin_size=_binary_{name}_bin_size",
                            "prog.bin", "prog.bin.o"], cwd=str(tdir))
        if r.returncode != 0:
            print(f"objcopy failed for user program: {name}")
            return 1
        shutil.copy2(str(tdir / "prog.bin.o"), str(eobj))
        user_embed_objs.append(str(eobj))


    # ---- W4 TEMPORARY musl hook (see build/w4_temp_musl_build.py) ------------
    # Links every source under user/apps/musl/ against the vendored musl 1.2.5
    # static libc instead of the small libc. The shim user/lib/musl_crt0.S builds
    # the Linux-style initial stack (argc/argv/envp/auxv) the blob loader does not.
    musl_apps = sorted((ROOT / "user" / "apps" / "musl").glob("*.c"))
    musl_crt0_obj = None
    musl_libc = ROOT / "build" / "musl" / "lib" / "libc.a"
    MUSL = ROOT / "tools" / "musl" / "src"
    MUSL_GEN = ROOT / "build" / "musl" / "gen"
    if musl_apps:
        if not musl_libc.exists():
            print("musl apps requested but build/musl/lib/libc.a is missing "
                  "(run tools/musl/build_musl_win.py)")
            return 1
        musl_cflags = ["--target=x86_64-unknown-none-elf", "-nostdinc",
                       "-ffreestanding", "-nostdlib", "-fno-builtin",
                       "-mcmodel=large", "-fno-pic", "-fno-pie",
                       "-fno-stack-protector", "-mno-red-zone", "-Os", "-std=c99",
                       "-D_XOPEN_SOURCE=700",
                       "-I" + str(MUSL / "arch" / "x86_64"),
                       "-I" + str(MUSL / "arch" / "generic"),
                       "-I" + str(MUSL_GEN / "src" / "internal"),
                       "-I" + str(MUSL / "src" / "include"),
                       "-I" + str(MUSL / "src" / "internal"),
                       "-I" + str(MUSL_GEN / "include"),
                       "-I" + str(MUSL / "include")]
        musl_crt0_obj = OBJ / "musl_crt0.o"
        r = subprocess.run([str(CC), "-c"] + musl_cflags + [
                               "-o", str(musl_crt0_obj),
                               str(ROOT / "user" / "lib" / "musl_crt0.S")])
        if r.returncode != 0:
            print("musl_crt0.S failed to compile")
            return 1
        for app in musl_apps:
            name = app.stem
            aobj = OBJ / f"userapp_musl_{name}.o"
            r = subprocess.run([str(CC), "-c"] + musl_cflags + ["-o", str(aobj), str(app)])
            if r.returncode != 0:
                print(f"musl user program failed to compile: {name}")
                return 1
            elf = BUILD / f"user_{name}.elf"
            binf = BUILD / f"user_{name}.bin"
            r = subprocess.run([str(LD), "-T", str(render), "--gc-sections",
                                "-o", str(elf), str(musl_crt0_obj), str(aobj),
                                str(musl_libc)])
            if r.returncode != 0:
                print(f"musl user program failed to link: {name}")
                return 1
            r = subprocess.run([str(OBJCOPY), "-O", "binary", str(elf), str(binf)])
            if r.returncode != 0:
                print(f"musl user program blob extraction failed: {name}")
                return 1
            size = binf.stat().st_size
            print(f"ring-3 musl program '{name}': {size} bytes (limit 32768)")
            if size > 8 * 4096:
                print(f"musl program '{name}' does not fit the 8-page load window")
                return 1
            shutil.copy2(str(binf), str(tdir / "prog.bin"))
            eobj = OBJ / f"userblob_{name}.o"
            r = subprocess.run([str(OBJCOPY), "-I", "binary", "-O", "elf64-x86-64",
                                "-B", "i386:x86-64",
                                "--rename-section", ".data=.rodata,alloc,load,readonly,data,contents",
                                "--redefine-sym", f"_binary_prog_bin_start=_binary_{name}_bin_start",
                                "--redefine-sym", f"_binary_prog_bin_end=_binary_{name}_bin_end",
                                "--redefine-sym", f"_binary_prog_bin_size=_binary_{name}_bin_size",
                                "prog.bin", "prog.bin.o"], cwd=str(tdir))
            if r.returncode != 0:
                print(f"objcopy failed for musl user program: {name}")
                return 1
            shutil.copy2(str(tdir / "prog.bin.o"), str(eobj))
            user_embed_objs.append(str(eobj))
    # ---- end W4 TEMPORARY musl hook -----------------------------------------

    # ---- logo assets ---------------------------------------------------------
    # The kernel never decodes PNG at runtime. `logo/` is the source of truth and
    # scripts/mklogo_assets.py turns the 24/48/1536 steps of the ladder into the C
    # arrays compiled here (the 768 px shutdown frame is an exact 2:1 decimation of
    # the 1536 master). The generated files are ignored by git and rebuilt when a
    # PNG or the generator is newer than them.
    logo_dir = ROOT / "logo"
    logo_c = ROOT / "kernel" / "gui" / "logo_assets.c"
    logo_h = ROOT / "kernel" / "gui" / "logo_assets.h"
    logo_gen = ROOT / "scripts" / "mklogo_assets.py"
    logo_pngs = [logo_dir / ("SutureOS_logo_%d.png" % n) for n in (24, 48, 1536)]
    missing = [str(p) for p in logo_pngs if not p.exists()]
    if missing:
        print("logo ladder missing: " + ", ".join(missing))
        return 1
    newest = max(p.stat().st_mtime for p in logo_pngs + [logo_gen])
    stale = (not logo_c.exists() or not logo_h.exists()
             or logo_c.stat().st_mtime < newest or logo_h.stat().st_mtime < newest)
    if stale:
        print("Generating kernel/gui/logo_assets.c from the logo/ PNG ladder...")
        r = subprocess.run([sys.executable, str(logo_gen)], cwd=str(ROOT))
        if r.returncode != 0:
            print("logo asset generation failed")
            return 1
        print("logo assets: %d bytes" % logo_c.stat().st_size)

    # Collect sources
    sources = []
    for pattern in ["boot/*.S", "arch/x86_64/*.c", "arch/x86_64/*.S", 
                    "kernel/**/*.c", "kernel/**/*.S", "lib/*.c"]:
        sources.extend(ROOT.glob(pattern))
    
    # Filter out ap_trampoline.S (needs NASM, compiled separately)
    sources = [s for s in sources if "ap_trampoline" not in str(s)]
    
    # Filter to only files (glob might return dirs for **)
    sources = [s for s in sources if s.is_file()]
    sources = sorted(set(sources))  # deduplicate
    
    if not sources:
        print("no sources found")
        return 1
    
    print(f"Found {len(sources)} source files")
    
    # ---- 1. Compile AP trampoline with NASM ----
    trampoline_src = ROOT / "kernel" / "smp" / "ap_trampoline.asm"
    trampoline_bin = BUILD / "ap_trampoline.bin"
    trampoline_src_str = str(trampoline_src)
    trampoline_bin_str = str(trampoline_bin)
    if os.path.exists(trampoline_src_str):
        print(f"Compiling AP trampoline: {trampoline_src_str}")
        result = subprocess.run([str(NASM), "-f", "bin", trampoline_src_str, "-o", trampoline_bin_str])
        if result.returncode != 0:
            print("AP trampoline compilation failed")
            return 1
        print(f"AP trampoline compiled: {trampoline_bin_str} ({os.path.getsize(trampoline_bin_str)} bytes)")
    else:
        print(f"AP trampoline source not found: {trampoline_src_str}")
        return 1
    
    # ---- 2. Convert trampoline binary to object file with objcopy ----
    # Workaround for MSYS2 objcopy not handling Unicode paths: copy to a
    # FIXED ASCII temp location and run objcopy with the bare file name
    # (cwd=temp_dir). objcopy derives the symbol name from the path it is
    # given: an absolute path yields
    # _binary_C__Users_..._ap_trampoline_bin_start, which the
    # --redefine-sym lines below cannot match. Passing "ap_trampoline.bin"
    # makes the symbols exactly _binary_ap_trampoline_bin_start/_end/_size,
    # so the rename works and the kernel gets stable C-visible symbols.
    trampoline_obj = OBJ / "ap_trampoline.bin.o"
    import tempfile, shutil
    temp_dir = Path(tempfile.gettempdir()) / "sutureos_build"
    temp_dir.mkdir(parents=True, exist_ok=True)
    temp_bin = temp_dir / "ap_trampoline.bin"
    temp_obj = temp_dir / "ap_trampoline.bin.o"
    
    # Copy to temp location
    shutil.copy2(trampoline_bin_str, temp_bin)
    
    print("Converting trampoline binary to object file...")
    result = subprocess.run([
        str(OBJCOPY), "-I", "binary", "-O", "elf64-x86-64", "-B", "i386:x86-64",
        "--rename-section", ".data=.text",  # put in .text section
        "--redefine-sym", "_binary_ap_trampoline_bin_start=ap_trampoline_bin_start",
        "--redefine-sym", "_binary_ap_trampoline_bin_end=ap_trampoline_bin_end",
        "--redefine-sym", "_binary_ap_trampoline_bin_size=ap_trampoline_bin_size",
        "ap_trampoline.bin", "ap_trampoline.bin.o"
    ], cwd=str(temp_dir))
    if result.returncode != 0:
        print("objcopy failed to convert trampoline binary")
        return 1
    
    # Copy back to build directory
    shutil.copy2(temp_obj, trampoline_obj)
    print(f"Trampoline object created: {trampoline_obj}")
    
    # Cleanup temp files
    try:
        os.remove(temp_bin)
        os.remove(temp_obj)
    except:
        pass
    
    # ---- 2b. CJK bitmap font blob (scripts/mkfont_cjk.py) ------------------
    # Generated from the SIL OFL-1.1 face shipped in the collection and embedded
    # like the other binaries (ASCII temp dir: MSYS2 objcopy hates Unicode paths).
    font_bin = BUILD / "font_cjk.bin"
    font_gen = ROOT / "scripts" / "mkfont_cjk.py"
    if (not font_bin.exists()) or (font_bin.stat().st_mtime < font_gen.stat().st_mtime):
        print("Generating CJK bitmap font...")
        gen = subprocess.run([sys.executable, str(font_gen)], cwd=str(ROOT))
        if gen.returncode != 0 or not font_bin.exists():
            print("CJK font generation failed")
            return 1

    font_obj = OBJ / "font_cjk.bin.o"
    temp_font_bin = temp_dir / "font_cjk.bin"
    temp_font_obj = temp_dir / "font_cjk.bin.o"
    shutil.copy2(font_bin, temp_font_bin)
    print("Converting CJK font blob to object file...")
    result = subprocess.run([
        str(OBJCOPY), "-I", "binary", "-O", "elf64-x86-64", "-B", "i386:x86-64",
        "--rename-section", ".data=.rodata,alloc,load,readonly,data,contents",
        "--redefine-sym", "_binary_font_cjk_bin_start=font_cjk_bin_start",
        "--redefine-sym", "_binary_font_cjk_bin_end=font_cjk_bin_end",
        "--redefine-sym", "_binary_font_cjk_bin_size=font_cjk_bin_size",
        "font_cjk.bin", "font_cjk.bin.o"
    ], cwd=str(temp_dir))
    if result.returncode != 0:
        print("objcopy failed for the CJK font blob")
        return 1
    shutil.copy2(temp_font_obj, font_obj)
    try:
        os.remove(temp_font_bin)
        os.remove(temp_font_obj)
    except OSError:
        pass
    print(f"CJK font object created: {font_obj}")

    # Collect sources
    sources = []
    for pattern in ["boot/*.S", "arch/x86_64/*.c", "arch/x86_64/*.S", 
                    "kernel/**/*.c", "kernel/**/*.S", "lib/*.c"]:
        sources.extend(ROOT.glob(pattern))
    
    # Filter out ap_trampoline.S (compiled separately as binary blob)
    sources = [s for s in sources if "ap_trampoline" not in str(s)]
    
    # Filter to only files (glob might return dirs for **)
    sources = [s for s in sources if s.is_file()]
    sources = sorted(set(sources))  # deduplicate
    
    if not sources:
        print("no sources found")
        return 1
    
    print(f"Found {len(sources)} source files")
    
    # Compile
    objs = []
    fail = 0
    for src in sources:
        rel = src.relative_to(ROOT)
        flat = str(rel).replace("\\", "__").replace("/", "__")
        obj_file = OBJ / (flat + ".o")
        
        print(f"Compiling {rel}")
        args = [str(CC), "-c"] + cflags + ["-o", str(obj_file), str(src)]
        result = subprocess.run(args)
        if result.returncode != 0:
            print(f"COMPILE FAIL: {rel}")
            fail += 1
        else:
            objs.append(str(obj_file))
    
    if fail > 0:
        print(f"{fail} file(s) failed to compile")
        return 1
    
    # Add trampoline + ring-3 user blob objects to link
    objs.append(str(trampoline_obj))
    objs.append(str(font_obj))
    if user_obj is not None:
        objs.append(str(user_obj))
    objs.extend(user_embed_objs)
    print(f"Compiled {len(objs)-3} source files + trampoline + font + user blob")
    
    # ---- Rust system-layer core (v0.36.0) -------------------------------
    # rust/suture-core is a no_std staticlib for x86_64-unknown-none. It is
    # optional: without the toolchain/target the kernel still links because
    # kernel/rust/probe.c carries weak fallbacks and reports "not linked".
    #
    # GNU ld never replaces a weak definition with an archive member it did not
    # pull, and pulling the whole staticlib would drag in compiler_builtins
    # (duplicate memcpy/memset with kernel/lib/string.c). So the crate object is
    # extracted from the archive and linked as a plain object - deterministic.
    rust_obj = None
    rust_manifest = ROOT / "rust" / "suture-core" / "Cargo.toml"
    if rust_manifest.exists():
        rustup_cargo = Path(os.environ.get("USERPROFILE", "")) / ".cargo" / "bin" / "cargo.exe"
        cargo = str(rustup_cargo) if rustup_cargo.exists() else "cargo"
        rust_target = "x86_64-unknown-none"
        print("Building Rust core (%s)..." % rust_target)
        r = subprocess.run(
            [cargo, "build", "--release", "--target", rust_target,
             "--manifest-path", str(rust_manifest)],
            cwd=str(ROOT), stdout=subprocess.PIPE, stderr=subprocess.STDOUT)
        lib = ROOT / "rust" / "suture-core" / "target" / rust_target / "release" / "libsuture_core.a"
        if r.returncode != 0 or not lib.exists():
            print("Rust core build FAILED (kernel keeps the C fallback):")
            sys.stdout.write(r.stdout.decode("utf-8", "replace")[-2000:])
        else:
            print("Rust core: %s (%d bytes)" % (lib.name, lib.stat().st_size))
            try:
                data = lib.read_bytes()
                if not data.startswith(b"!<arch>\n"):
                    raise ValueError("not an ar archive")
                # First pass: collect the GNU long-name table (member "//").
                members = []
                longnames = b""
                pos = 8
                while pos + 60 <= len(data):
                    hdr = data[pos:pos + 60]
                    name = hdr[0:16].decode("ascii", "replace").strip()
                    size_field = hdr[48:58].decode("ascii", "replace").strip()
                    if not size_field.isdigit():
                        break
                    size = int(size_field)
                    body = data[pos + 60:pos + 60 + size]
                    if name == "//":
                        longnames = body
                    else:
                        members.append((name, body))
                    pos += 60 + size + (size & 1)
                # Second pass: resolve "/<offset>" names through the table.
                for name, body in members:
                    real = name
                    if name.startswith("/") and name[1:].strip().isdigit():
                        off = int(name[1:].strip())
                        tail = longnames[off:]
                        real = tail.split(b"/\n", 1)[0].split(b"\n", 1)[0].decode(
                            "ascii", "replace")
                    if real.endswith(".o") and "suture_core-" in real:
                        rust_obj = BUILD / "rust_core.o"
                        rust_obj.write_bytes(body)
                        print("Rust core object: %s (%d bytes) from %s"
                              % (rust_obj.name, len(body), real))
            except Exception as exc:                 # noqa: BLE001
                print("Rust core extraction failed: %r" % exc)
                rust_obj = None

    # ---- Rust GUI stack (Slint 1.18 + software renderer, prototype) -------
    # rust/suture-gui is a staticlib that contains the WHOLE Slint tree (~450
    # archive members), so unlike suture-core we need every object, not just the
    # crate's own one. What makes this link work:
    #   * compiler_builtins IS included: the target is soft-float (the kernel is
    #     built -mno-sse), so Slint's f32 math compiles to calls like __addsf3 /
    #     __mulsf3 / __fixsfsi which only compiler_builtins provides.
    #   * its memcpy/memset/memmove/memcmp/bcmp definitions are WEAK in the Rust
    #     archive (verified with x86_64-elf-nm: "W memset", "W memcpy", ...) and
    #     kernel/lib/string.c defines them STRONG, so the kernel's win and there
    #     is no duplicate-symbol error.
    #   * only this crate's objects are extracted, and suture-core contributes a
    #     single object, so the two Rust crates never bring two copies of `core`.
    gui_objs = []
    gui_manifest = ROOT / "rust" / "suture-gui" / "Cargo.toml"
    if gui_manifest.exists():
        rustup_cargo = Path(os.environ.get("USERPROFILE", "")) / ".cargo" / "bin" / "cargo.exe"
        cargo = str(rustup_cargo) if rustup_cargo.exists() else "cargo"
        rust_target = "x86_64-unknown-none"
        print("Building Rust GUI stack (Slint, %s)..." % rust_target)
        r = subprocess.run(
            [cargo, "build", "--release", "--target", rust_target,
             "--manifest-path", str(gui_manifest)],
            cwd=str(ROOT), stdout=subprocess.PIPE, stderr=subprocess.STDOUT)
        lib = (ROOT / "rust" / "suture-gui" / "target" / rust_target
               / "release" / "libsuture_gui.a")
        if r.returncode != 0 or not lib.exists():
            print("Rust GUI build FAILED (kernel keeps the C fallback):")
            sys.stdout.write(r.stdout.decode("utf-8", "replace")[-3000:])
        else:
            print("Rust GUI: %s (%d bytes)" % (lib.name, lib.stat().st_size))
            try:
                data = lib.read_bytes()
                if not data.startswith(b"!<arch>\n"):
                    raise ValueError("not an ar archive")
                members = []
                longnames = b""
                pos = 8
                while pos + 60 <= len(data):
                    hdr = data[pos:pos + 60]
                    name = hdr[0:16].decode("ascii", "replace").strip()
                    size_field = hdr[48:58].decode("ascii", "replace").strip()
                    if not size_field.isdigit():
                        break
                    size = int(size_field)
                    body = data[pos + 60:pos + 60 + size]
                    if name == "//":
                        longnames = body
                    elif name != "/":
                        members.append((name, body))
                    pos += 60 + size + (size & 1)
                outdir = BUILD / "rust_gui"
                outdir.mkdir(parents=True, exist_ok=True)
                skipped = 0
                for name, body in members:
                    real = name
                    if name.startswith("/") and name[1:].strip().isdigit():
                        off = int(name[1:].strip())
                        tail = longnames[off:]
                        real = tail.split(b"/\n", 1)[0].split(b"\n", 1)[0].decode(
                            "ascii", "replace")
                    if not real.endswith(".o"):
                        continue
                    stem = os.path.basename(real).split("-")[0]
                    obj = outdir / ("%03d_%s.o" % (len(gui_objs), stem))
                    obj.write_bytes(body)
                    gui_objs.append(str(obj))
                print("Rust GUI objects: %d extracted (soft-float intrinsics included)"
                      % len(gui_objs))
            except Exception as exc:                 # noqa: BLE001
                print("Rust GUI extraction failed: %r" % exc)
                gui_objs = []

    # ---- ring-3 desktop shell (M3, v0.74) ---------------------------------
    # Link the very same Rust GUI objects (plus the user libc and shim) into a
    # disk ELF at 0x40000000 so `startgui-user` (and, once validated, startgui)
    # can run the desktop shell as a ring-3 process.
    if gui_objs:
        print("Building ring-3 desktop shell (guishell ELF)...")
        r = subprocess.run([sys.executable, str(ROOT / "scripts" / "build_guishell.py")])
        if r.returncode != 0:
            print("guishell ELF build FAILED")
            return 1

    # Link
    elf = BUILD / "kernel.elf"
    if rust_obj is not None:
        objs.append(str(rust_obj))
    objs.extend(gui_objs)
    # --gc-sections: the Slint staticlib brings ~420 objects (one per CGU) and
    # most of that tree is unreachable from the kernel entry point. The linker
    # script has ENTRY(_start) and KEEP(*(.multiboot)), so the boot path and
    # everything reachable from it stays; the dead Rust/slint sections go.
    ld_base = [str(LD), "-T", str(ROOT / "boot" / "linker.ld"),
               "--gc-sections", "-o", str(elf)]
    print("Linking...")
    # Windows caps a command line at 32767 characters and the Slint staticlib
    # adds ~450 objects (one per CGU), which is well past that ("WinError 206:
    # filename or extension too long"). GNU ld takes its inputs from an
    # @response file, one argument per line, so the link is file-driven.
    if len(" ".join(objs)) > 20000:
        rsp = BUILD / "link.rsp"
        rsp.write_text("\n".join('"' + o.replace("\\", "/") + '"' for o in objs),
                       encoding="utf-8")
        print("link response file: %s (%d objects)" % (rsp.name, len(objs)))
        result = subprocess.run(ld_base + ["@" + str(rsp).replace("\\", "/")])
    else:
        result = subprocess.run(ld_base + objs)
    if result.returncode != 0:
        print("link failed")
        return 1

    print(f"BUILD OK -> {elf}")
    subprocess.run([str(LD), "--version"])
    print(f"kernel.elf: {elf.stat().st_size} bytes")
    return 0

if __name__ == "__main__":
    sys.exit(main())
