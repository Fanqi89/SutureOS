#!/usr/bin/env python3
"""SutureOS v0.76: terminal-only install acceptance (GUI/extra features = no).

The installer wizard now asks:
    Install extra features and the GUI desktop? [Y/n]

Answering "n" must produce a system that is ONLY SutureKernel's console + the
full SutureOS shell:

  Phase 1  Boot the ISO with a blank 128 MiB disk, install with the GUI
           question answered "n" (root password set, no normal user).
  Phase 2  Host-side: the installed FAT32 volume must have NO /GUISHELL, the
           /SUTUREOS/INSTALLED marker must say gui=no, the limine.conf must
           have no "(direct GUI)" entry and both entries must carry the
           `installed` cmdline marker.
  Phase 3  Boot the disk alone: the login gate appears, root logs in with the
           installer password, the terminal shell works (`help`), and
           `startgui` FAILS with the terminal-only message instead of starting
           a desktop.

Usage: py -3 scripts/nogui_install_acceptance.py
"""
import os
import re
import sys
from pathlib import Path

ROOT = Path(__file__).resolve().parent.parent
sys.path.insert(0, str(ROOT / "scripts"))
import installer_acceptance as inst   # noqa: E402  (reuse Qmp/Serial helpers)
import verify_fat32_write as fv        # noqa: E402  (host-side FAT32 parser)

DISK = ROOT / "build" / "nogui_disk.img"
SERIAL1 = ROOT / "build" / "serial_nogui_install.log"
SERIAL2 = ROOT / "build" / "serial_nogui_boot.log"
ROOT_PW = "sutroot"


def main() -> int:
    c = inst.Checker()
    print("=== phase 1: install with GUI/extra features = n ===")
    if DISK.exists():
        DISK.unlink()
    with open(DISK, "wb") as f:
        f.truncate(128 * 1024 * 1024)
    args = ["-cdrom", "build/sutureos.iso", "-boot", "d",
            "-drive", f"id=disk0,file={DISK.as_posix()},format=raw,if=none",
            "-device", "ide-hd,drive=disk0,bus=ide.0",
            "-no-reboot", "-no-shutdown"]
    proc = inst.run_qemu(DISK, SERIAL1, args, "nogui-install")
    serial = inst.Serial(SERIAL1)
    qmp = None
    try:
        qmp = inst.Qmp(inst.QMP_PORT)
        inst.wait_ready(qmp, serial)
        qmp.type("install"); qmp.key("ret")
        serial.wait_for(r"install medium: ISO9660", timeout=40, name="installer start")
        serial.wait_for(r"Target disk index", timeout=15)
        qmp.type("0"); qmp.key("ret")
        serial.wait_for(r"Type 'yes' to continue", timeout=15)
        qmp.type("yes"); qmp.key("ret")
        serial.wait_for(r"root password \(empty", timeout=15)
        qmp.type(ROOT_PW); qmp.key("ret")
        serial.wait_for(r"repeat root password", timeout=15)
        qmp.type(ROOT_PW); qmp.key("ret")
        serial.wait_for(r"Create a normal user", timeout=15)
        qmp.type("n"); qmp.key("ret")
        serial.wait_for(r"Install extra features and the GUI desktop", timeout=15)
        qmp.type("n"); qmp.key("ret")
        m = serial.wait_for(r"GUI/extra features: (\w+)", timeout=15, name="gui answer")
        c.check(m.group(1) == "no", "installer recorded the GUI answer as no", m.group(1))
        serial.wait_for(r"^\[install\] done \(drive (\d+),", timeout=900, name="[install] done")
        serial.wait_for(r"user@suturekernel:~\$ ", timeout=120, name="prompt after install")
    finally:
        try:
            qmp.quit()
        except Exception:
            pass
        try:
            proc.wait(timeout=25)
        except Exception:
            proc.kill()

    log1 = SERIAL1.read_text(encoding="utf-8", errors="replace")
    c.check("terminal-only install message shown",
            "GUI/extra features not selected" in log1)
    c.check("no GUISHELL copied by the terminal-only install",
            "[install]   /GUISHELL" not in log1)

    print("\n=== phase 2: host-side verification of the installed volume ===")
    img = DISK.read_bytes()
    vol = img[inst.PART_LBA * 512:]
    f = fv.parse(vol)
    names = [n.upper() for n in f["entries"].keys()]
    c.check("installed volume has no /GUISHELL", "GUISHELL" not in names,
            "entries=%d" % len(names))
    entry = f["entries"].get("KERNEL.ELF") or f["entries"].get("kernel.elf")
    c.check("installed volume has /KERNEL.ELF", entry is not None)
    if entry:
        data = f["read_chain"](entry[0], entry[1])
        target = (ROOT / "build" / "kernel.elf").read_bytes()
        c.check("/KERNEL.ELF is byte-identical to build/kernel.elf", data == target)
    # limine.conf text lives in the FAT32 data area: search the volume bytes.
    conf = vol.split(b"timeout: 0", 1)[-1][:1200] if b"timeout: 0" in vol else b""
    c.check("limine.conf has no '(direct GUI)' entry", b"direct GUI" not in conf)
    c.check("limine.conf carries the installed cmdline marker", b"installed" in conf)
    # the INSTALLED marker content
    mi = vol.find(b"gui=no")
    c.check("INSTALLED marker records gui=no", mi >= 0)

    print("\n=== phase 3: boot the terminal-only disk alone ===")
    args = ["-drive", f"id=disk0,file={DISK.as_posix()},format=raw,if=none",
            "-device", "ide-hd,drive=disk0,bus=ide.0", "-boot", "c",
            "-no-reboot", "-no-shutdown"]
    proc = inst.run_qemu(DISK, SERIAL2, args, "nogui-boot")
    serial = inst.Serial(SERIAL2)
    qmp = None
    try:
        qmp = inst.Qmp(inst.QMP_PORT)
        serial.wait_for(r"SutureKernel login: ", timeout=120, name="login gate")
        c.check(True, "terminal-only disk boots into the login gate")
        qmp.type("root"); qmp.key("ret")
        serial.wait_for(r"Password: ", timeout=20, name="password prompt")
        qmp.type(ROOT_PW); qmp.key("ret")
        serial.wait_for(r"root@suturekernel:~\# ", timeout=60, name="root shell")
        c.check(True, "root logged in with the installer password")

        def run(cmd):
            qmp.type(cmd); qmp.key("ret")

        run("startgui")
        m = serial.wait_for(r"startgui: (.+)", timeout=30, name="startgui answer")
        c.check("this installed system was set up without the GUI" in m.group(1) or
                "terminal-only" in m.group(1),
                "startgui fails on a terminal-only install", m.group(1).strip()[:80])
        c.check("no desktop started", "[gui-shell] shell: loop started" not in serial.text)
        run("help")
        serial.wait_for(r"built-in|type 'help'|commands", timeout=20, name="shell responds")
        c.check(True, "the SutureOS shell still answers commands")
        c.check("no PANIC", "PANIC" not in serial.text)
    finally:
        try:
            qmp.quit()
        except Exception:
            pass
        try:
            proc.wait(timeout=25)
        except Exception:
            proc.kill()
    print("\nchecks=%d ok=%d fail=%d" % (c.checks, c.checks - len(c.fails), len(c.fails)))
    return 0 if not c.fails else 1


if __name__ == "__main__":
    sys.exit(main())
