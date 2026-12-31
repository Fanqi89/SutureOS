#!/usr/bin/env python3
"""Reverse test for the SutureKernel core boundary (v0.76.0-alpha).

A boundary check is only worth something if it actually rejects the things
it claims to exclude.  This script feeds known-bad inputs to the SAME audit
predicates that scripts/kcore_acceptance.py uses and requires each to FAIL,
while the untouched core artifacts PASS:

  1. the full SutureOS kernel ELF (build/kernel.elf) must be rejected by the
     core symbol audit (it links GUI, Rust-GUI, shell and Wayland symbols);
  2. a copy of the pristine core archive with one real excluded object injected
     (build/obj/kernel__shell__shell.c.o, ...__gui__gui.c.o,
     ...__ipc__wl_server.c.o, ...__gui__slint_bridge.c.o) must be rejected by
     the archive audit (forbidden member) AND by the symbol audit once the
     archive is linked, or at minimum by the member audit;
  3. the pristine core ELF/archive must still PASS both audits (control).

Every injected case prints "injected -> check FAILED as required", and the
script ends with RESULT: PASS only when all cases behave as specified.

Run:
    py -3 scripts/build_suturekernel.py   (and scripts/build.py for the full ELF)
    py -3 scripts/kcore_reverse_test.py
"""
import shutil
import subprocess
import sys
from pathlib import Path

ROOT = Path(__file__).resolve().parent.parent
BUILD = ROOT / "build"
KC = BUILD / "kcore"
KC_ELF = BUILD / "suturekernel.elf"
ARCHIVE = KC / "libsuturekernel.a"
FULL_ELF = BUILD / "kernel.elf"
REV = BUILD / "kcore-reverse"
NM = ROOT / "tools" / "cross" / "bin" / "x86_64-elf-nm.exe"
AR = ROOT / "tools" / "cross" / "bin" / "x86_64-elf-ar.exe"

# --- the audit predicates (kept in sync with scripts/kcore_acceptance.py) ---
FORBIDDEN_SYMBOLS = ["gui_render", "gui_activate_app", "gui_apps_launch", "gui_start",
                     "suture_gui_shell_step", "suture_gui_interactive_step",
                     "slint_gui_run_shell", "slint_gui_run_interactive",
                     "slint_gui_linked", "suturekernel_gui",
                     "shell_run", "shell_process_line",
                     "wl_server_pump", "wl_server_desktop_pump",
                     "wl_server_accept", "wl_sock_pump_fd", "g_logo24"]
FORBIDDEN_MEMBER_KEYS = ("_gui_", "_shell_", "_install_", "_wl_server", "_wl_sock",
                         "_wl_view", "logo_", "hello_app", "boot_banner")


def nm_symbols(path):
    nm = subprocess.run([str(NM), str(path)], capture_output=True, text=True)
    return {line.split()[-1] for line in nm.stdout.splitlines() if line.split()}


def archive_members(path):
    at = subprocess.run([str(AR), "t", str(path)], capture_output=True, text=True)
    return [m.strip() for m in at.stdout.splitlines() if m.strip()]


def audit_symbols(path):
    """Return the list of forbidden symbols found in an ELF ([] = clean)."""
    syms = nm_symbols(path)
    return sorted(s for s in FORBIDDEN_SYMBOLS if s in syms)


def audit_archive(path):
    """Return the list of forbidden member names in an archive ([] = clean)."""
    members = archive_members(path)
    return [m for m in members if any(k in m for k in FORBIDDEN_MEMBER_KEYS)]


def main():
    checks = []
    def check(name, cond, detail=""):
        checks.append((name, bool(cond)))
        print("  [%s] %s%s" % ("ok" if cond else "FAIL", name,
                               ("  (%s)" % detail) if detail else ""), flush=True)

    for p in (KC_ELF, ARCHIVE, FULL_ELF):
        check("%s exists" % p.name, p.exists())
    if not all(p.exists() for p in (KC_ELF, ARCHIVE, FULL_ELF)):
        return finish(checks)

    # ---- 1. the full SutureOS ELF must be rejected by the core symbol audit --
    leaked = audit_symbols(FULL_ELF)
    check("full SutureOS kernel ELF is rejected by the core symbol audit",
          len(leaked) >= 3,
          "forbidden symbols found: %d (%s...)" % (len(leaked), ", ".join(leaked[:5])))

    # ---- 2. pristine core is clean (control) --------------------------------
    clean_syms = audit_symbols(KC_ELF)
    clean_members = audit_archive(ARCHIVE)
    check("pristine core ELF passes the symbol audit", not clean_syms,
          "leaked=%s" % clean_syms)
    check("pristine core archive passes the member audit", not clean_members,
          "bad=%s" % clean_members[:6])

    # ---- 3. inject real excluded objects into a copy of the core archive ----
    if REV.exists():
        shutil.rmtree(REV)
    REV.mkdir(parents=True)
    injections = [
        ("kernel__shell__shell.c.o", "distribution shell"),
        ("kernel__gui__gui.c.o", "C GUI"),
        ("kernel__ipc__wl_server.c.o", "Wayland server"),
        ("kernel__gui__slint_bridge.c.o", "Rust GUI bridge"),
    ]
    for obj_name, label in injections:
        src = BUILD / "obj" / obj_name
        if not src.exists():
            check("injection object %s exists" % obj_name, False, "missing")
            continue
        dirty = REV / ("libsuturekernel+" + obj_name + ".a")
        shutil.copy2(ARCHIVE, dirty)
        r = subprocess.run([str(AR), "r", str(dirty), str(src)],
                           capture_output=True, text=True)
        if r.returncode != 0:
            check("inject %s into core archive" % label, False, r.stderr.strip()[:120])
            continue
        # The member audit MUST catch it.
        bad = audit_archive(dirty)
        check("injected %s is rejected by the archive member audit" % label,
              len(bad) >= 1, "bad members=%s" % bad[:3])
        # The injected object's own symbols must also trip the symbol audit
        # when we look at the object directly (same predicate, real symbols).
        obj_leak = audit_symbols(src)
        check("injected %s object carries forbidden symbols" % label,
              len(obj_leak) >= 1, "symbols=%s" % obj_leak[:5])

    # ---- 4. summary ---------------------------------------------------------
    rejected_full = len(leaked) >= 3
    injected_ok = all(c for n, c in checks if n.startswith("injected"))
    check("reverse test conclusion: every injected/known-bad input was rejected",
          rejected_full and injected_ok and not clean_syms and not clean_members)
    return finish(checks)


def finish(checks):
    ok = sum(1 for _, c in checks if c)
    print("[kcore-reverse] checks=%d ok=%d fail=%d" % (len(checks), ok, len(checks) - ok))
    print("[kcore-reverse] RESULT:", "PASS" if ok == len(checks) else "FAIL")
    return 0 if ok == len(checks) else 1


if __name__ == "__main__":
    sys.exit(main())
