#!/usr/bin/env python3
"""SutureOS W4 libc acceptance: the Linux syscall surface from ring 3.

Gate for docs/kernel-userland-split.md §4.1 work package W4:

  1. `run musltest` - a ring-3 program linked against user/lib that exercises
     printf, malloc, file I/O, dup/dup2, pipe, readv/writev, pread/pwrite, uname,
     clock_getres/clock_nanosleep, prlimit64 and the epoll trio over a real
     AF_UNIX socketpair. Its pass line is `[musltest] printf ok malloc ok file ok`
     and its own accounting line is `[musltest] checks ok=N fail=0`.
  2. The numbers that used to answer -ENOSYS are proven positively inside that run
     (epoll_create1/epoll_ctl/epoll_wait return real values; rseq is the one
     deliberate -ENOSYS and the fixture asserts the exact -38).
  3. Regressions: the pre-existing `run hello` still works and `ls /mnt/fat` still
     lists the FAT32 volume.

QEMU only (this kernel has no real-hardware test rig); the log says so.

  py -3 scripts/mkfat32_testimg.py
  py -3 scripts/libc_acceptance.py
"""
import os
import re
import shutil
import subprocess
import time
import sys

ROOT = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
BUILD = os.path.join(ROOT, 'build')
LOG = os.path.join(BUILD, 'serial_libc.log')
ARGS = os.path.join(BUILD, 'qemu_libc.args')
PORT = '45931'          # W4's own QMP port range (45931-45939)


def fixture():
    """Fresh FAT32 test volume: a dirty one makes the boot FAT32 self-test stall."""
    subprocess.run([sys.executable, os.path.join(ROOT, 'scripts', 'mkfat32_testimg.py')],
                   cwd=ROOT, check=True, stdout=subprocess.DEVNULL)
    src = os.path.join(BUILD, 'fat32.img')
    dst = os.path.join(BUILD, 'fat32_ata.img')
    if os.path.exists(src):
        shutil.copy2(src, dst)


def run_qemu(keys, log_name, after=8, boot_wait=90, key_delay=700):
    log_path = os.path.join(BUILD, log_name)
    if os.path.exists(log_path):
        os.remove(log_path)
    with open(ARGS, 'w', encoding='ascii', newline='') as fh:
        fh.write('-cdrom build/sutureos.iso -boot d -smp 2 -no-reboot -no-shutdown '
                 '-drive id=adisk,file=build/fat32_ata.img,format=raw,if=ide\n')
    # v0.73: the boot got longer (W1/W3/W5 + musl), so a fixed sleep before
    # typing can fire while the kernel is still starting and the whole key
    # burst is dropped (observed: log ends at the prompt with no commands).
    # Wait for the shell prompt in the log, then add a settle margin.
    deadline = time.time() + boot_wait + 60
    while time.time() < deadline:
        try:
            with open(log_path, encoding='utf-8', errors='replace') as fh:
                if 'user@suturekernel:~$' in fh.read():
                    break
        except OSError:
            pass
        time.sleep(1.0)
    time.sleep(3.0)

    subprocess.run(['powershell', '-NoProfile', '-File',
                    os.path.join(ROOT, 'scripts', 'qemu_boot.ps1'),
                    '-SerialLog', 'build/' + log_name,
                    '-ArgFile', 'build/qemu_libc.args',
                    '-BootWaitSeconds', str(boot_wait), '-MonitorPort', PORT,
                    '-KeyDelayMs', str(key_delay),
                    '-Keys', ';'.join(keys), '-AfterKeysSeconds', str(after)],
                   cwd=ROOT, check=False)
    with open(log_path, encoding='utf-8', errors='replace') as fh:
        return fh.read()
    with open(LOG, encoding='utf-8', errors='replace') as fh:
        return fh.read()


def send_keys(text):
    """QMP sendkey names: one key at a time (the kernel's PS/2 ring drops bursts)."""
    out = []
    for ch in text:
        if ch == ' ':
            out.append('spc')
        elif ch == '/':
            out.append('slash')
        elif ch == '.':
            out.append('dot')
        elif ch == '-':
            out.append('minus')
        else:
            out.append(ch.lower())
    return out


def main():
    fixture()
    # Two boots, not one: the PS/2 -> shell path drops keys when one burst carries
    # more than a couple of commands (the first two `run` lines of a 4-command
    # burst were eaten in the first attempt). At most two commands per boot with a
    # 700 ms/key cadence is the discipline the other SutureOS gates use.
    log_a = run_qemu(send_keys('run muslhello') + ['ret']
                     + send_keys('run musltest') + ['ret'],
                     'serial_libc_musl.log', after=45)
    log_b = run_qemu(send_keys('run hello') + ['ret']
                     + send_keys('ls /mnt/fat') + ['ret'],
                     'serial_libc_regress.log', after=10)
    log = log_a + '\n' + log_b
    with open(LOG, 'w', encoding='utf-8', errors='replace') as fh:
        fh.write(log)

    m = re.search(r'\[musltest\] checks ok=(\d+) fail=(\d+)', log)
    ok = int(m.group(1)) if m else 0
    fail = int(m.group(2)) if m else -1

    checks = [
        # --- musl-static program (the W4 main deliverable) ------------------
        ('run muslhello reached ring 3', '[musl] hello printf' in log),
        ('musl printf/malloc/strlen work',
         '[musl] hello printf n=7 strlen=64 first=A' in log),
        # --- the small-libc fixture ----------------------------------------
        ('run musltest reached ring 3',
         '[musltest] printf:' in log),
        ('gate line: printf ok malloc ok file ok',
         '[musltest] printf ok malloc ok file ok' in log),
        ('musltest accounting is green', fail == 0 and ok >= 15,
         'ok=%d fail=%d' % (ok, fail)),
        ('musltest reports RESULT PASS', '[musltest] RESULT PASS' in log),
        # --- the numbers W4 added ------------------------------------------
        ('pread64/pwrite64', 'ok   pread/pwrite' in log or '[musltest] pread/pwrite ok' in log),
        ('readv/writev', '[musltest] readv/writev ok' in log),
        ('dup', '[musltest] dup ok' in log),
        ('dup2', '[musltest] dup2 ok' in log),
        ('pipe', '[musltest] pipe ok' in log),
        ('uname says SutureOS', 'sysname=SutureOS' in log),
        ('clock_getres reports a real resolution',
         re.search(r'\[musltest\] clock getres=\d+ns monotonic advanced=1', log) is not None),
        ('prlimit64 answers RLIM_INFINITY', 'prlimit nofile cur=18446744073709551615' in log),
        ('epoll: readiness mapping + control plane + timeout',
         '[musltest] epoll(fd+ctl+timeout) ok' in log),
        ('AF_UNIX socketpair returns two distinct fds (W2 fix)',
         re.search(r'\[musltest\] epoll note: socketpair fds=(\d+),(\d+)', log) is not None
         and (lambda m: m.group(1) != m.group(2))(
             re.search(r'\[musltest\] epoll note: socketpair fds=(\d+),(\d+)', log))),
        ('prctl set/get name', '[musltest] prctl ok' in log),
        ('rseq is honestly -ENOSYS (-38)', 'rseq=-38' in log),
        ('set_robust_list accepted (not stored)', 'set_robust_list=0' in log),
        # --- regressions ----------------------------------------------------
        ('old `run hello` still works', 'hello from Vimtu64 C userland' in log),
        ('hello shows argc/pid', re.search(r'\[HELLO\] argc=1 argv0=user64 pid=', log) is not None),
        ('ls /mnt/fat still lists the volume', 'HELLO.TXT' in log or 'hello.txt' in log.lower()),
        ('no kernel PANIC', '[PANIC]' not in log and 'PANIC in Rust GUI' not in log),
    ]

    def truthy(cond):
        return bool(cond)

    passed = sum(1 for c in checks if truthy(c[1]))
    for c in checks:
        name, cond = c[0], c[1]
        detail = c[2] if len(c) > 2 else ''
        print('  [%s] %s%s' % ('ok' if truthy(cond) else 'FAIL', name,
                               ('  (%s)' % detail) if detail and not truthy(cond) else ''))
    total = len(checks)
    print('[libc] checks=%d ok=%d fail=%d' % (total, passed, total - passed))
    print('[libc] RESULT:', 'PASS' if passed == total else 'FAIL')
    print('[libc] QEMU-only evidence (no real-hardware run)')
    return 0 if passed == total else 1


if __name__ == '__main__':
    sys.exit(main())
