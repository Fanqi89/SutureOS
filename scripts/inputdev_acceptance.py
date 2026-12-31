#!/usr/bin/env python3
"""SutureOS /dev/input/event0 acceptance (W3, M1 gate: inputdev_acceptance.py).

Boots the ISO, runs the ring-3 fixture `run evtest`, and injects REAL input
through QMP (the same PS/2 controller the machine uses) while the fixture sits in
a blocking read:

  keyboard   a, b, Enter        -> EV_KEY 30 / 48 / 28 with value 1 and 0
  pointer    mouse_move +40/+25 -> EV_REL REL_X +40, REL_Y +25 (screen direction)
  buttons    left press/release -> EV_KEY BTN_LEFT 272 value 1 then 0
  framing    every packet ends  -> EV_SYN SYN_REPORT

The fixture prints every event, so the gate asserts the exact Linux keycodes,
the accumulated REL deltas and the SYN separation from the serial log - i.e. the
evdev ABI from docs/kernel-userland-split.md §4.3, not just "read returned".

  py -3 scripts/mkfat32_testimg.py
  py -3 scripts/inputdev_acceptance.py
"""
import json
import os
import socket
import subprocess
import sys
import time

ROOT = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
QEMU = r'C:\Program Files\qemu\qemu-system-x86_64.exe'
SERIAL = 'build/serial_inputdev.log'
QMP_PORT = 45922

# what the gate injects and therefore expects
EXPECT_RELX = 40
EXPECT_RELY = 25


class Qmp:
    def __init__(self, port, timeout=60):
        deadline = time.time() + timeout
        last = None
        while time.time() < deadline:
            try:
                self.s = socket.create_connection(('127.0.0.1', port), timeout=20)
                break
            except OSError as e:                    # noqa: PERF233 - retry loop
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


def main():
    log_abs = os.path.join(ROOT, SERIAL)
    if os.path.exists(log_abs):
        os.remove(log_abs)

    argv = [QEMU, '-machine', 'pc', '-m', '256', '-display', 'none', '-vga', 'std',
            '-serial', 'file:' + SERIAL,
            '-qmp', 'tcp:127.0.0.1:%d,server,nowait' % QMP_PORT,
            '-cdrom', 'build/sutureos.iso', '-boot', 'd',
            '-drive', 'id=adisk,file=build/fat32_ata.img,format=raw,if=ide',
            '-smp', '2', '-no-reboot', '-no-shutdown']
    print('[inputdev] ' + ' '.join(argv), flush=True)
    proc = subprocess.Popen(argv, cwd=ROOT)

    def log_text():
        try:
            with open(log_abs, encoding='utf-8', errors='replace') as fh:
                return fh.read()
        except OSError:
            return ''

    def wait_for(needle, timeout):
        deadline = time.time() + timeout
        while time.time() < deadline:
            if needle in log_text():
                return True
            time.sleep(0.5)
        return False

    checks = []
    try:
        q = Qmp(QMP_PORT)

        def key(k, d=0.07):
            q.hmp('sendkey ' + k)
            time.sleep(d)

        def typ(text):
            for ch in text:
                key(ch if ch != ' ' else 'spc')

        if not wait_for('user@suturekernel:~$ ', 180):
            raise RuntimeError('shell prompt never appeared')
        time.sleep(0.6)

        typ('run evtest')
        key('ret')

        if not wait_for('[evtest] reading (blocking', 150):
            raise RuntimeError('fixture never reached its read loop')
        time.sleep(0.8)

        # ---- real keyboard input (PS/2 set-1 -> Linux keycodes) ----
        for k in ('a', 'b', 'ret'):
            key(k, 0.35)

        # ---- real pointer movement + a left click ----
        # QMP mouse_move dx dy is 1:1 with PS/2 pixels and dy is screen-down.
        q.hmp('mouse_move %d %d' % (EXPECT_RELX, EXPECT_RELY))
        time.sleep(0.4)
        q.hmp('mouse_button 1')
        time.sleep(0.25)
        q.hmp('mouse_button 0')
        time.sleep(0.8)

        wait_for('[evtest] RESULT PASS', 60)
    finally:
        try:
            q.cmd('quit')
        except Exception:                           # noqa: BLE001 - teardown
            pass
        try:
            proc.wait(timeout=20)
        except subprocess.TimeoutExpired:
            proc.kill()

    log = log_text()

    def check(name, cond, detail=''):
        checks.append((name, bool(cond), detail))

    # ---- device + ioctl surface ------------------------------------------
    check('fixture opened /dev/input/event0 and got a device fd (>= 400)',
          'ok   open("/dev/input/event0") returns a device fd (>= 400)' in log)
    check('[dev] event0 opened in the log', '[dev] /dev/input/event0 opened' in log)
    check('EVIOCGVERSION returns evdev 1.0.1',
          'ok   EVIOCGVERSION returns evdev 1.0.1' in log)
    check('EVIOCGNAME returns a device name',
          'ok   EVIOCGNAME returns a device name' in log)
    check('EVIOCGID reports an i8042 bus device',
          'ok   EVIOCGID reports an i8042 bus device' in log)
    check('unknown ioctl is -ENOTTY', 'ok   unknown ioctl is -ENOTTY' in log)
    check('a second opener gets its own descriptor',
          'ok   a second opener gets its own descriptor' in log)
    check('O_NONBLOCK read returns -EAGAIN when empty',
          'ok   O_NONBLOCK read returns -EAGAIN' in log)

    # ---- exact Linux keycodes -------------------------------------------
    check('KEY_A (30) press delivered', '[evtest] ev type=1 code=30 value=1' in log)
    check('KEY_A (30) release delivered', '[evtest] ev type=1 code=30 value=0' in log)
    check('KEY_B (48) press delivered', '[evtest] ev type=1 code=48 value=1' in log)
    check('KEY_ENTER (28) press delivered', '[evtest] ev type=1 code=28 value=1' in log)
    check('BTN_LEFT (272) press delivered', '[evtest] ev type=1 code=272 value=1' in log)
    check('BTN_LEFT (272) release delivered', '[evtest] ev type=1 code=272 value=0' in log)

    # ---- relative pointer deltas ----------------------------------------
    check('REL_X carries exactly the injected +%d' % EXPECT_RELX,
          '[evtest] ev type=2 code=0 value=%d' % EXPECT_RELX in log)
    check('REL_Y carries exactly the injected +%d' % EXPECT_RELY,
          '[evtest] ev type=2 code=1 value=%d' % EXPECT_RELY in log)
    import re
    m = re.search(r'\[evtest\] summary: events=(\d+) syn=(\d+) keys=(\d+) rels=(\d+) '
                  r'relx=(-?\d+) rely=(-?\d+)', log)
    if m:
        events, syns, keys, rels = (int(m.group(1)), int(m.group(2)),
                                    int(m.group(3)), int(m.group(4)))
        relx, rely = int(m.group(5)), int(m.group(6))
        check('accumulated REL_X == %d' % EXPECT_RELX, relx == EXPECT_RELX, relx)
        check('accumulated REL_Y == %d' % EXPECT_RELY, rely == EXPECT_RELY, rely)
        check('events are only EV_SYN/EV_KEY/EV_REL', events == syns + keys + rels,
              'events=%d syn=%d keys=%d rels=%d' % (events, syns, keys, rels))
        check('every packet is closed by a SYN (syns >= keys)', syns >= keys,
              'syn=%d keys=%d' % (syns, keys))
    else:
        check('fixture printed its event summary', False)

    check('SYN_REPORT separators present', '[evtest] syn 1' in log)
    check('fixture verdict is RESULT PASS', '[evtest] RESULT PASS' in log)
    check('no fixture FAIL line', '[evtest] FAIL' not in log)
    check('no kernel PANIC', 'PANIC' not in log.upper().replace('NO PANIC', ''))

    passed = sum(1 for _, ok, _ in checks if ok)
    for name, ok, detail in checks:
        print('  [%s] %s%s' % ('ok' if ok else 'FAIL', name,
                               ('  (%s)' % detail) if (detail and not ok) else ''))
    print('[inputdev] checks=%d ok=%d fail=%d' % (len(checks), passed, len(checks) - passed))
    print('[inputdev] RESULT:', 'PASS' if passed == len(checks) else 'FAIL')
    return 0 if passed == len(checks) else 1


if __name__ == '__main__':
    sys.exit(main())
