#!/usr/bin/env python3
"""SutureOS W1 acceptance: modern per-process user address space (VMA, lazy, guards).

Boots the ISO in QEMU, drives the kernel shell over QMP (character by character:
the SutureOS shell input ring is polled, so a bulk sendkey batch loses keys) and
runs the four phases of the ring-3 fixture `user/apps/memvma.c`:

  run memvma    non-fatal: mmap 64 MiB -> write+read every page -> munmap ->
                remap 64 MiB (proves the PMM got the frames back) -> brk
                grow/touch/shrink -> mprotect RO/RW and a refused W+X ->
                an oversized mapping is refused; prints RESULT PASS.
  run memvma2   writes outside every segment  -> #PF -> `[vma] fault kind=unmapped`
  run memvma3   touches the stack guard page  -> `[vma] fault kind=stack-guard`
  run memvma4   mprotects its code page R-X and writes it -> kind=code-write

Host-side assertions (serial log only, independent of the kernel build):
  - boot self-tests still 16/16 and the userspace selftest PASSes;
  - the 64 MiB mapping lives inside the mmap region; every page round-trips;
    munmap + remap succeed; brk and mprotect behave; W^X is enforced;
  - the PMM free-page count before/after the run differs by at most 2;
  - each fatal phase logs the expected [vma] fault kind and the ring-3 killer
    (`exit 128+14`), then the shell comes back;
  - no kernel PANIC.

Usage:
    py -3 scripts/mkfat32_testimg.py
    py -3 scripts/memvma_acceptance.py
(the script rebuilds the FAT32 fixture itself, so a dirty test volume does not
turn into a phantom [fat32] self-test failure).
"""
import json
import os
import re
import shutil
import socket
import subprocess
import sys
import time

ROOT = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
QEMU = r'C:\Program Files\qemu\qemu-system-x86_64.exe'
QMP_PORT = 45907
SERIAL = 'build/serial_memvma.log'
LOG_ABS = os.path.join(ROOT, SERIAL)

# The fixture is a ring-3 program; 64 MiB of anonymous mapping needs room in the
# PMM, so the gate boots with more RAM than the GUI gates.
MEM = '512'

# (shell command, serial marker that means "this phase is over", timeout s)
PHASES = [
    ('run memvma', '[memvma] RESULT PASS', 420),
    ('run memvma2', 'run: memvma2 exited with 142', 120),
    ('run memvma3', 'run: memvma3 exited with 142', 120),
    ('run memvma4', 'run: memvma4 exited with 142', 120),
]


class Qmp:
    def __init__(self, port, timeout=120):
        deadline = time.time() + timeout
        last = None
        while time.time() < deadline:
            try:
                self.s = socket.create_connection(('127.0.0.1', port), timeout=20)
                break
            except OSError as e:
                last = e
                time.sleep(0.2)
        else:
            raise RuntimeError('QMP never listened: %r' % (last,))
        self.f = self.s.makefile('rwb')
        self._read()
        self.cmd('qmp_capabilities')

    def _read(self):
        while True:
            line = self.f.readline()
            if not line:
                raise RuntimeError('QMP closed')
            obj = json.loads(line.decode('utf-8'))
            if 'event' in obj:
                continue
            return obj

    def cmd(self, name, **args):
        msg = {'execute': name}
        if args:
            msg['arguments'] = args
        self.f.write((json.dumps(msg) + '\n').encode('utf-8'))
        self.f.flush()
        return self._read()

    def hmp(self, line):
        r = self.cmd('human-monitor-command', **{'command-line': line})
        return (r.get('return') or '').strip()


KEY = {' ': 'spc', '/': 'slash', '.': 'dot', '-': 'minus', '_': 'shift-minus'}


def key_name(ch):
    if ch in KEY:
        return KEY[ch]
    if ch.isalpha() and ch.isupper():
        return 'shift-' + ch.lower()
    if ch.isdigit() or (ch.isalpha() and ch.islower()):
        return ch
    raise ValueError('no sendkey mapping for %r' % ch)


def logtext(path):
    try:
        with open(path, encoding='utf-8', errors='replace') as fh:
            return fh.read()
    except OSError:
        return ''


def wait_for_prompt(proc, path, timeout=420):
    deadline = time.time() + timeout
    while time.time() < deadline:
        if 'user@suturekernel:~$ ' in logtext(path):
            return True
        if proc.poll() is not None:
            print('[memvma] QEMU exited early (rc=%s); serial tail:' % proc.returncode)
            print('\n'.join(logtext(path).splitlines()[-15:]))
            return False
        time.sleep(0.4)
    print('[memvma] timed out waiting for the shell prompt (%d s); tail:' % timeout)
    print('\n'.join(logtext(path).splitlines()[-15:]))
    return False


def fresh_fixture():
    py = sys.executable
    r = subprocess.run([py, os.path.join(ROOT, 'scripts', 'mkfat32_testimg.py')],
                       cwd=ROOT, capture_output=True, text=True)
    if r.returncode != 0:
        print('[memvma] FAT32 fixture generation FAILED\n' + r.stdout + r.stderr)
        return False
    shutil.copy2(os.path.join(ROOT, 'build', 'fat32.img'),
                 os.path.join(ROOT, 'build', 'fat32_ata.img'))
    return True


def qemu_argv():
    return [QEMU, '-machine', 'pc', '-m', MEM, '-display', 'none',
            '-serial', 'file:' + SERIAL.replace('\\', '/'),
            '-qmp', 'tcp:127.0.0.1:%d,server,nowait' % QMP_PORT,
            '-cdrom', 'build/sutureos.iso', '-boot', 'd',
            '-drive', 'id=adisk,file=build/fat32_ata.img,format=raw,if=ide',
            '-smp', '2', '-no-reboot']


def type_line(q, text, delay=0.075):
    for ch in text:
        q.hmp('sendkey ' + key_name(ch))
        time.sleep(delay)
    q.hmp('sendkey ret')
    time.sleep(0.6)


def drive_session():
    """Boot once and run the four phases. Returns (log, ok)."""
    if os.path.exists(LOG_ABS):
        os.remove(LOG_ABS)
    argv = qemu_argv()
    print('[memvma] ' + ' '.join(argv), flush=True)
    proc = subprocess.Popen(argv, cwd=ROOT)
    ok = True
    try:
        if not wait_for_prompt(proc, LOG_ABS):
            return logtext(LOG_ABS), False
        q = Qmp(QMP_PORT, timeout=180)
        for cmd, marker, timeout in PHASES:
            print('[memvma] key> ' + cmd, flush=True)
            type_line(q, cmd)
            deadline = time.time() + timeout
            while time.time() < deadline:
                if marker in logtext(LOG_ABS):
                    print('[memvma]      < ' + marker, flush=True)
                    break
                if proc.poll() is not None:
                    raise RuntimeError('QEMU exited while waiting for %r' % marker)
                time.sleep(0.5)
            else:
                print('[memvma] TIMEOUT waiting for %r' % marker, flush=True)
                ok = False
                break
            time.sleep(0.5)
        try:
            q.cmd('quit')
        except Exception:
            pass
    except (OSError, RuntimeError, ValueError) as e:
        print('[memvma] QEMU/QMP session lost mid-run (%r) - retrying' % (e,), flush=True)
        ok = False
    finally:
        try:
            proc.wait(timeout=30)
        except subprocess.TimeoutExpired:
            proc.kill()
            try:
                proc.wait(timeout=10)
            except subprocess.TimeoutExpired:
                pass
    return logtext(LOG_ABS), ok


def parse_free(log):
    """The [vma] pmm free before/after lines of the *memvma* program (phase 1)."""
    m = re.search(r'\[vma\] pmm free before=(\d+) \(program \'memvma\'\)', log)
    before = int(m.group(1)) if m else None
    # after-lines follow their program exit; take the one after the memvma run
    m2 = re.search(r"run: memvma exited with 0.*?\[vma\] pmm free after=(\d+)",
                   log, re.S)
    after = int(m2.group(1)) if m2 else None
    return before, after


def main():
    if not os.path.exists(os.path.join(ROOT, 'build', 'sutureos.iso')):
        print('[memvma] build/sutureos.iso is missing: run scripts/build_iso.py first')
        return 1
    if not fresh_fixture():
        return 1
    log = ''
    ok = False
    for attempt in range(1, 4):
        if attempt > 1:
            print('[memvma] attempt %d/3' % attempt, flush=True)
        log, ok = drive_session()
        if ok:
            break
    if not ok:
        print('[memvma] RESULT: FAIL (QEMU session could not be completed)')
        return 1

    checks = []

    def check(name, cond, detail=''):
        checks.append((name, bool(cond), detail))

    # ---- the kernel's own self-tests ---------------------------------------
    check('boot self-tests are still 16/16',
          '[stitch] selftests: 16/16 passed' in log)
    check('userspace VMA selftest PASSes',
          re.search(r'userspace selftest: RESULT PASS \((\d+)/\1\)', log) is not None)
    check('fork/COW selftest reports no failure',
          'fork selftest: RESULT FAIL' not in log,
          'see serial log')
    check('no kernel PANIC', 'PANIC' not in log.upper().replace('NO PANIC', ''))

    # ---- phase 1: the address space itself --------------------------------
    m = re.search(r'\[memvma\] mmap 64 MiB ok va=0x([0-9a-f]+)', log)
    va = int(m.group(1), 16) if m else None
    check('mmap 64 MiB succeeded', va is not None)
    check('the mapping landed inside the mmap region 0x50000000..0x70000000',
          va is not None and 0x50000000 <= va < 0x70000000,
          hex(va) if va is not None else 'no va')
    check('every one of the 16384 pages round-trips (lazy allocation works)',
          '[memvma] wrote+read 16384 pages, mismatches=0' in log)
    check('munmap succeeded', '[memvma] munmap 64 MiB ok' in log)
    check('a second 64 MiB mapping succeeds (frames returned to the PMM)',
          '[memvma] remap 64 MiB ok (PMM pages reclaimed)' in log)
    check('brk starts at USER_HEAP_START 0x44000000',
          '[memvma] brk base=0x44000000' in log)
    check('brk grow / page write / shrink works',
          '[memvma] brk grow/touch/shrink ok' in log)
    check('mprotect RW->RO->RW works and W+X is refused',
          '[memvma] mprotect RO/RW ok, W+X refused' in log)
    check('an oversized mapping is refused (512 MiB mmap region)',
          '[memvma] oversize mmap refused (mmap region is 512 MiB)' in log)
    check('the fixture reports RESULT PASS', '[memvma] RESULT PASS' in log)
    check('the shell saw exit code 0', 'run: memvma exited with 0' in log)

    # ---- PMM accounting ----------------------------------------------------
    before, after = parse_free(log)
    check('the PMM free-page count was logged before and after the run',
          before is not None and after is not None,
          'before=%r after=%r' % (before, after))
    check('every page the run used came back to the PMM (|delta| <= 2)',
          before is not None and after is not None and abs(after - before) <= 2,
          'delta=%r' % ((after - before) if (before is not None and after is not None) else None))

    # ---- the three fatal phases -------------------------------------------
    check('out-of-bounds write: [vma] fault kind=unmapped',
          re.search(r'\[vma\] fault va=0x41800000 kind=unmapped', log) is not None)
    check('out-of-bounds write: the process was killed (exit 128+14)',
          'run: memvma2 exited with 142' in log)
    check('stack guard page: [vma] fault kind=stack-guard',
          re.search(r'\[vma\] fault va=0x7f000000 kind=stack-guard', log) is not None)
    check('stack guard page: the process was killed (exit 128+14)',
          'run: memvma3 exited with 142' in log)
    check('code page write: [vma] fault kind=code-write',
          re.search(r'\[vma\] fault va=0x[0-9a-f]+ kind=code-write', log) is not None)
    check('code page write: the process was killed (exit 128+14)',
          'run: memvma4 exited with 142' in log)
    check('the shell came back after every killed program',
          log.count('user@suturekernel:~$ ') >= 4, 'prompt count=%d' % log.count('user@suturekernel:~$ '))

    failed = [n for n, ok2, _d in checks if not ok2]
    for name, ok2, detail in checks:
        print('  [%s] %s%s' % ('ok' if ok2 else 'FAIL', name,
                               (' (%s)' % detail) if (detail and not ok2) else ''))
    print('[memvma] checks=%d ok=%d fail=%d'
          % (len(checks), len(checks) - len(failed), len(failed)))
    print('[memvma] RESULT:', 'PASS' if not failed else 'FAIL')
    return 0 if not failed else 1


if __name__ == '__main__':
    sys.exit(main())
