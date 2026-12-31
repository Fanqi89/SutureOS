#!/usr/bin/env python3
"""Acceptance for the standalone SutureKernel core (v0.76.0-alpha).

Proves, with real artifacts and a real QEMU boot:
  1. build/suturekernel.elf, build/kcore/libsuturekernel.a and
     build/suturekernel.iso exist and are substantially smaller than the full
     SutureOS kernel;
  2. the core ELF/archive link SutureKernel's OWN terminal (flanterm + CJK +
     log ring) and its OWN kernel console (kernel/core/kconsole.c) - the
     default init task of the core image;
  3. the core ELF/archive contain no SutureOS GUI, distribution shell,
     Wayland service, Logo or Rust-GUI implementation (symbol + archive audit);
  4. the core ISO boots through Limine in QEMU straight into the kernel
     console, whose screen shows SutureKernel-only branding (no SutureOS
     name/version, no "type startgui" hint), passes the 16/16 core self-tests,
     answers built-in commands, and reports distribution commands (startgui,
     ...) as unavailable instead of pretending to run them.

Run:
    py -3 scripts/build_suturekernel.py
    py -3 scripts/kcore_acceptance.py
"""
import os
import re
import subprocess
import sys
from pathlib import Path

ROOT = Path(__file__).resolve().parent.parent
BUILD = ROOT / "build"
KC = BUILD / "kcore"
KC_ELF = BUILD / "suturekernel.elf"
ARCHIVE = KC / "libsuturekernel.a"
KC_ISO = BUILD / "suturekernel.iso"
FULL_ELF = BUILD / "kernel.elf"
LOG = BUILD / "serial_kcore.log"
ARGS = BUILD / "kcore_qemu.args"
NM = ROOT / "tools" / "cross" / "bin" / "x86_64-elf-nm.exe"
AR = ROOT / "tools" / "cross" / "bin" / "x86_64-elf-ar.exe"


def version():
    h = (ROOT / "include" / "sutureos" / "version.h").read_text(encoding="utf-8")
    def n(k):
        return re.search(r"#define\s+SUTUREOS_VERSION_%s\s+(\d+)" % k, h).group(1)
    pre = re.search(r'#define\s+SUTUREOS_VERSION_PRE\s+"([^"]+)"', h).group(1)
    return "%s.%s.%s-%s" % (n("MAJOR"), n("MINOR"), n("PATCH"), pre)


def kernel_version():
    h = (ROOT / "include" / "sutureos" / "kernel_name.h").read_text(encoding="utf-8")
    def n(k):
        return re.search(r"#define\s+SUTUREKERNEL_VERSION_%s\s+(\d+)" % k, h).group(1)
    pre = re.search(r'#define\s+SUTUREKERNEL_VERSION_PRE\s+"([^"]+)"', h).group(1)
    return "%s.%s.%s-%s" % (n("MAJOR"), n("MINOR"), n("PATCH"), pre)


def nm_symbols(path):
    nm = subprocess.run([str(NM), str(path)], capture_output=True, text=True)
    return {line.split()[-1] for line in nm.stdout.splitlines() if line.split()}


def archive_members(path):
    at = subprocess.run([str(AR), "t", str(path)], capture_output=True, text=True)
    return [m.strip() for m in at.stdout.splitlines() if m.strip()]


def main():
    ver = version()
    kver = kernel_version()
    checks = []
    def check(name, cond, detail=""):
        checks.append((name, bool(cond), detail))
        print("  [%s] %s%s" % ("ok" if cond else "FAIL", name,
                               ("  (%s)" % detail) if detail else ""), flush=True)

    for p in (KC_ELF, ARCHIVE, KC_ISO):
        check("%s exists" % p.name, p.exists(), "%d bytes" % p.stat().st_size if p.exists() else "missing")
    if not (KC_ELF.exists() and ARCHIVE.exists() and KC_ISO.exists()):
        return finish(checks)

    check("core and distribution versions are independent but both at %s" % ver,
          kver == ver and ver.startswith("%s." % ver.split(".")[0]),
          "kernel=%s system=%s" % (kver, ver))

    # ---- static boundary: symbols in the final core ELF ----
    syms = nm_symbols(KC_ELF)
    required = ["_start", "kernel_main", "moe_pmm_free_count",
                "syscall_init", "sched_eevdf_start", "moe_pmm_init"]
    check("core symbols are linked",
          all(s in syms for s in required),
          "missing=%s" % [s for s in required if s not in syms])

    # SutureKernel's own terminal + kernel console MUST be present.
    core_console = ["suturekernel_console", "console_getc", "term_init_from_limine",
                    "term_available", "term_putc", "term_clear", "cjk16_init",
                    "flanterm_fb_init", "log_ring_putc", "console_putc"]
    check("SutureKernel's own terminal + kernel console are linked",
          all(s in syms for s in core_console),
          "missing=%s" % [s for s in core_console if s not in syms])

    # The distribution layers MUST NOT be linked.
    forbidden = ["gui_render", "gui_activate_app", "gui_apps_launch", "gui_start",
                 "suture_gui_shell_step", "suture_gui_interactive_step",
                 "slint_gui_run_shell", "slint_gui_run_interactive",
                 "slint_gui_linked", "suturekernel_gui",
                 "shell_run", "shell_process_line",
                 "wl_server_pump", "wl_server_desktop_pump",
                 "wl_server_accept", "wl_sock_pump_fd", "g_logo24"]
    leaked = [s for s in forbidden if s in syms]
    check("no GUI / Rust-GUI / distribution shell / Wayland symbols in core ELF",
          not leaked, "leaked=%s" % leaked)
    sus = sorted(s for s in syms
                 if s.startswith(("suture_gui_", "slint_gui_", "gui_render",
                                  "wl_server_", "wl_sock_")) or s in ("shell_run", "shell_process_line"))
    check("no residual GUI-family symbols", not sus, "matches=%s" % sus[:12])

    # ---- archive members: the excluded layers are absent ----
    members = archive_members(ARCHIVE)
    forbidden_members = [m for m in members
                         if any(k in m for k in ("_gui_", "_shell_", "_install_",
                                                 "_wl_server", "_wl_sock", "_wl_view",
                                                 "logo_", "hello_app", "boot_banner"))]
    check("archive excludes GUI/shell/install/Wayland/Logo/app/banner objects",
          not forbidden_members, "bad=%s" % forbidden_members[:8])
    wanted_members = ["kernel_core_kconsole.c.o", "kernel_term_term.c.o",
                      "kernel_term_cjk16.c.o", "kernel_term_log_ring.c.o",
                      "kernel_main_kmain.c.o", "kernel_core_kcore_compat.c.o",
                      "kernel_term_flanterm_flanterm.c.o"]
    have = {m.split("/")[-1] for m in members}
    check("archive contains kernel console + terminal + core objects",
          all(w in have for w in wanted_members),
          "missing=%s (%d objects)" % ([w for w in wanted_members if w not in have], len(members)))

    if FULL_ELF.exists():
        kc_size = KC_ELF.stat().st_size
        full_size = FULL_ELF.stat().st_size
        check("core image is at most half the full SutureOS kernel",
              kc_size * 2 <= full_size, "core=%d full=%d" % (kc_size, full_size))

    # ---- real QEMU boot of the core ISO (Limine, serial log) ----
    if LOG.exists():
        LOG.unlink()
    ARGS.write_text("-cdrom build/suturekernel.iso -boot d -smp 2 -m 256 "
                    "-no-reboot -no-shutdown\n", encoding="ascii")
    rc = subprocess.run(
        ["powershell", "-NoProfile", "-File",
         str(ROOT / "scripts" / "qemu_boot.ps1"),
         "-SerialLog", "build\\serial_kcore.log",
         "-ArgFile", "build\\kcore_qemu.args",
         "-BootWaitSeconds", "95", "-AfterKeysSeconds", "12",
         "-MonitorPort", "46661",
         "-Keys", "h;e;l;p;ret;v;e;r;s;i;o;n;ret;f;r;e;e;m;e;m;ret;s;t;a;r;t;g;u;i;ret"],
        cwd=str(ROOT), stdout=subprocess.PIPE, stderr=subprocess.STDOUT).returncode
    log = LOG.read_text(encoding="utf-8", errors="replace") if LOG.exists() else ""
    check("QEMU boot helper exited 0", rc == 0, "rc=%d" % rc)
    check("kernel console is the default init task",
          "[suturekernel] kernel console task created (tid=" in log)
    check("core module self-tests 16/16 PASS",
          "[stitch] selftests: 16/16 passed" in log and
          "[stitch] all self-tests PASSED" in log)
    check("banner shows SutureKernel %s" % kver,
          ("SutureKernel %s" % kver) in log, "kernel=%s" % kver)
    check("kernel console banner printed",
          "SutureKernel console - type 'help' for commands" in log)
    check("prompt is suturekernel#", "suturekernel# " in log)
    # The screen must not advertise the distribution or how to enter a desktop.
    boot = log.split("SutureKernel console", 1)[0]
    check("no SutureOS distribution name/version on the core screen",
          "SutureOS 0." not in boot and "SutureOS 0." not in log,
          "")
    check("no 'type startgui' hint anywhere in the log",
          "type 'startgui'" not in log and 'Type \'startgui\'' not in log)
    # Built-in commands really ran.
    check("built-in help lists the kernel console commands",
          "SutureKernel built-in console commands:" in log and
          "  help       this list" in log)
    check("built-in version reports SutureKernel %s" % kver,
          ("SutureKernel %s" % kver) in log.split("suturekernel# version", 1)[-1])
    m = re.search(r"pmm_free_pages=(\d+)", log)
    check("built-in freemem reported free pages", bool(m) and int(m.group(1)) > 0,
          m.group(0) if m else "missing")
    # Distribution-only commands must FAIL honestly in the core image.
    check("startgui is reported as not available in the core image",
          "SutureKernel: 'startgui' is not available" in log and
          "this is the SutureKernel core image" in log)
    check("startgui did NOT start any desktop",
          "[gui-shell]" not in log and "[gui] " not in log and
          "slint_gui_run_shell" not in log)
    check("no Wayland server / distribution shell boot lines",
          "[wl] minimal Wayland server" not in log and
          "Shell task created" not in log and
          "kernel console task created" in log)
    check("no kernel PANIC", "PANIC" not in log.upper().replace("NO PANIC", ""))
    return finish(checks)


def finish(checks):
    ok = sum(1 for _, c, _ in checks if c)
    print("[kcore] checks=%d ok=%d fail=%d" % (len(checks), ok, len(checks) - ok))
    print("[kcore] RESULT:", "PASS" if ok == len(checks) else "FAIL")
    return 0 if ok == len(checks) else 1


if __name__ == "__main__":
    sys.exit(main())
