#!/usr/bin/env python3
"""Acceptance for the standalone SutureKernel core (v0.75.0).

Proves, with real artifacts and a real QEMU boot:
  1. build/suturekernel.elf, build/kcore/libsuturekernel.a and
     build/suturekernel.iso exist and are substantially smaller than the full
     SutureOS kernel;
  2. the core ELF/archive contain no GUI, shell, terminal, Wayland, Logo or
     Rust-GUI implementation (symbol + archive member audit);
  3. the init task comes from the separately-compiled adopter example
     (examples/suturekernel-hello/main.c -> hello_app.o), not from the archive;
  4. the ISO boots through Limine in QEMU to the SutureKernel banner, passes
     the 16/16 core module self-tests, runs the adopter init task, reaches
     RESULT: PASS and never panics.

Run:
    py -3 scripts/build_suturekernel.py
    py -3 scripts/kcore_acceptance.py
"""
import os
import re
import subprocess
import sys
import time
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


def main():
    ver = version()
    checks = []
    def check(name, cond, detail=""):
        checks.append((name, bool(cond), detail))
        print("  [%s] %s%s" % ("ok" if cond else "FAIL", name,
                               ("  (%s)" % detail) if detail else ""), flush=True)

    for p in (KC_ELF, ARCHIVE, KC_ISO):
        check("%s exists" % p.name, p.exists(), "%d bytes" % p.stat().st_size if p.exists() else "missing")
    if not (KC_ELF.exists() and ARCHIVE.exists() and KC_ISO.exists()):
        return finish(checks)

    # ---- static boundary: symbols in the final core ELF ----
    nm = subprocess.run([str(NM), str(KC_ELF)], capture_output=True, text=True)
    syms = {line.split()[-1] for line in nm.stdout.splitlines() if line.split()}
    required = ["_start", "kernel_main", "suturekernel_main", "moe_pmm_free_count",
                "syscall_init", "sched_eevdf_start", "moe_pmm_init"]
    check("core symbols are linked",
          all(s in syms for s in required),
          "missing=%s" % [s for s in required if s not in syms])
    forbidden = ["gui_render", "gui_activate_app", "gui_apps_launch", "gui_start",
                 "suture_gui_shell_step", "suture_gui_interactive_step",
                 "slint_gui_run_shell", "slint_gui_run_interactive",
                 "shell_run", "wl_server_pump", "wl_server_desktop_pump",
                 "wl_server_accept", "wl_sock_pump_fd", "g_logo24"]
    leaked = [s for s in forbidden if s in syms]
    check("no GUI / Rust-GUI / shell / Wayland symbols in core ELF",
          not leaked, "leaked=%s" % leaked)
    sus = sorted(s for s in syms
                 if s.startswith(("suture_gui_", "slint_gui_", "gui_render",
                                  "wl_server_", "wl_sock_")) or s == "shell_run")
    check("no residual GUI-family symbols", not sus, "matches=%s" % sus[:12])

    # ---- archive members: the app and the excluded layers are absent ----
    at = subprocess.run([str(AR), "t", str(ARCHIVE)], capture_output=True, text=True)
    members = [m.strip() for m in at.stdout.splitlines() if m.strip()]
    forbidden_members = [m for m in members
                         if any(k in m for k in ("_gui_", "_shell_", "_term_", "_wl_",
                                                 "logo_", "hello_app"))]
    check("archive excludes GUI/shell/terminal/Wayland/Logo/app objects",
          not forbidden_members, "bad=%s" % forbidden_members[:8])
    check("archive contains core + compat objects",
          any("kmain.c.o" in m for m in members) and
          any("kcore_compat.c.o" in m for m in members),
          "%d objects" % len(members))
    check("adopter init is linked from outside the archive",
          "suturekernel_main" in syms and
          not any("hello_app" in m for m in members))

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
         "-BootWaitSeconds", "95", "-MonitorPort", "46661"],
        cwd=str(ROOT), stdout=subprocess.PIPE, stderr=subprocess.STDOUT).returncode
    log = LOG.read_text(encoding="utf-8", errors="replace") if LOG.exists() else ""
    check("QEMU boot helper exited 0", rc == 0, "rc=%d" % rc)
    check("SutureKernel banner with current version",
          ("SutureKernel %s" % ver) in log, "version=%s" % ver)
    check("core module self-tests 16/16 PASS",
          "[stitch] selftests: 16/16 passed" in log and
          "[stitch] all self-tests PASSED" in log)
    check("kernel init task was created by scheduler",
          "[suturekernel] init task created (tid=" in log)
    check("adopter example init ran on the kernel",
          "[suturekernel] image: libsuturekernel.a + examples/suturekernel-hello" in log and
          "[suturekernel] adopter init task ran; no GUI or shell linked" in log)
    m = re.search(r"\[suturekernel\] evidence: pmm_free_pages=(\d+) tick=(\d+) ns=(\d+)", log)
    check("live kernel services supplied evidence",
          bool(m) and int(m.group(1)) > 0 and int(m.group(3)) > 0,
          m.group(0) if m else "missing")
    check("adopter init task reports RESULT: PASS",
          "[suturekernel] RESULT: PASS" in log)
    check("no kernel PANIC", "PANIC" not in log.upper().replace("NO PANIC", ""))
    check("no desktop/shell/Wayland boot lines",
          "[gui-shell]" not in log and "[gui] " not in log and
          "[wl] minimal Wayland server" not in log and
          "Shell task created" not in log)
    return finish(checks)


def finish(checks):
    ok = sum(1 for _, c, _ in checks if c)
    print("[kcore] checks=%d ok=%d fail=%d" % (len(checks), ok, len(checks) - ok))
    print("[kcore] RESULT:", "PASS" if ok == len(checks) else "FAIL")
    return 0 if ok == len(checks) else 1


if __name__ == "__main__":
    sys.exit(main())
