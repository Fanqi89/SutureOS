#!/usr/bin/env python3
"""SutureOS /dev/fb0 acceptance (W3, M1 gate: scripts/fbdev_acceptance.py).

Boots the ISO, runs the ring-3 fixture `run fbtest`, and proves the framebuffer
device end to end:

  guest side (serial log)     open /dev/fb0 -> FBIOGET_VSCREENINFO/FSCREENINFO
                              -> mmap(MAP_SHARED) -> second open -EBUSY
                              -> write() before mmap -EFAULT -> FBIOBLANK -ENOSYS
                              -> FBIOPUT_VSCREENINFO same mode 0 / changed -EINVAL
  host side (QMP screendump)  the 200x100 block at (100,100) is EXACTLY red,
                              its 1 px ring is EXACTLY white, and every other
                              pixel equals the marker fill colour the fixture
                              painted over the whole screen -> the mmap wrote the
                              real scanout and nothing else.

The fixture paints the whole screen with the marker colour AFTER its last console
line and then idles, so the host capture cannot be disturbed by terminal
scrollback (that is why "outside the block" can be checked strictly instead of
excluding a text band).

  py -3 scripts/mkfat32_testimg.py
  py -3 scripts/fbdev_acceptance.py
"""
import json
import os
import socket
import subprocess
import sys
import time

ROOT = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
QEMU = r'C:\Program Files\qemu\qemu-system-x86_64.exe'
SERIAL = 'build/serial_fbdev.log'
SHOT = 'build/fbdev_shot.ppm'
QMP_PORT = 45921

# geometry the fixture draws (user/apps/fbtest.c)
BLK_X, BLK_Y, BLK_W, BLK_H = 100, 100, 200, 100
FILL = (0x1E, 0x2A, 0x3C)
RED = (255, 0, 0)
WHITE = (255, 255, 255)


class Qmp:
    def __init__(self, port, timeout=60):
        deadline = time.time() + timeout
        last = None
        while time.time() < deadline:
            try:
                self.s = socket.create_connection(('127.0.0.1', port), timeout=20)
                break
            except OSError as e:                    # noqa: PERF203 - retry loop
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


def read_ppm(path):
    with open(path, 'rb') as fh:
        data = fh.read()
    if not data.startswith(b'P6'):
        raise RuntimeError('not a P6 PPM: %r' % data[:16])
    # P6 <w> <h> <max>\n  (QEMU writes single spaces and one newline)
    parts = []
    i = 2
    while len(parts) < 3:
        while i < len(data) and data[i:i + 1].isspace():
            i += 1
        if data[i:i + 1] == b'#':
            while i < len(data) and data[i:i + 1] != b'\n':
                i += 1
            continue
        j = i
        while j < len(data) and not data[j:j + 1].isspace():
            j += 1
        parts.append(int(data[i:j]))
        i = j
    while i < len(data) and data[i:i + 1].isspace():
        i += 1
    w, h, maxv = parts
    if maxv != 255:
        raise RuntimeError('unsupported PPM maxval %d' % maxv)
    px = data[i:i + w * h * 3]
    if len(px) != w * h * 3:
        raise RuntimeError('short PPM payload: %d != %d' % (len(px), w * h * 3))
    return w, h, px


def main():
    log_abs = os.path.join(ROOT, SERIAL)
    shot_abs = os.path.join(ROOT, SHOT)
    for p in (log_abs, shot_abs):
        if os.path.exists(p):
            os.remove(p)

    argv = [QEMU, '-machine', 'pc', '-m', '256', '-display', 'none', '-vga', 'std',
            '-serial', 'file:' + SERIAL,
            '-qmp', 'tcp:127.0.0.1:%d,server,nowait' % QMP_PORT,
            '-cdrom', 'build/sutureos.iso', '-boot', 'd',
            '-drive', 'id=adisk,file=build/fat32_ata.img,format=raw,if=ide',
            '-smp', '2', '-no-reboot', '-no-shutdown']
    print('[fbdev] ' + ' '.join(argv), flush=True)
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

        typ('run fbtest')
        key('ret')

        if not wait_for('[fbtest] drawing:', 150):
            raise RuntimeError('fixture never reached the drawing step')
        # the pattern is painted right after that line; let the last console
        # writes land, then capture the framebuffer
        time.sleep(2.0)
        q.hmp('screendump ' + SHOT)
        time.sleep(0.6)
        # the fixture keeps idling while it is on screen, so its own verdict is
        # only printed afterwards - collect it as well
        wait_for('[fbtest] RESULT PASS', 60)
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

    # ---- guest side -------------------------------------------------------
    check('fixture opened /dev/fb0 and got a device fd (>= 400)',
          'ok   open("/dev/fb0") returns a device fd (>= 400)' in log)
    check('[dev] /dev/fb0 opened single holder in the log',
          '[dev] /dev/fb0 opened' in log and 'single holder' in log)
    check('mode reported (xres/yres/bpp/pitch)',
          '[fbtest] var: xres=' in log and 'bpp=' in log)
    check('fix screen info reported (smem_len / line_length)',
          '[fbtest] fix: id=' in log and 'line_length=' in log)
    check('second open is refused with -EBUSY',
          'ok   second open is refused with -EBUSY' in log)
    check('write() before mmap is -EFAULT',
          'ok   write() before mmap is -EFAULT' in log)
    check('mmap(MAP_SHARED) succeeded and is uncached (PWT|PCD)',
          '[dev] /dev/fb0 mmap ->' in log and '(PWT|PCD' in log)
    check('mmap(MAP_PRIVATE) is refused', 'ok   mmap(MAP_PRIVATE) is refused' in log)
    check('mmap(len > smem_len) is refused',
          'ok   mmap(len > smem_len) is refused' in log)
    check('FBIOPUT_VSCREENINFO accepts the current mode',
          'ok   FBIOPUT_VSCREENINFO accepts the current mode' in log)
    check('FBIOPUT_VSCREENINFO rejects a different mode',
          'ok   FBIOPUT_VSCREENINFO rejects a different mode with -EINVAL' in log)
    check('FBIOBLANK is -ENOSYS (no fake success)',
          'ok   FBIOBLANK reports -ENOSYS' in log)
    check('unknown ioctl is -ENOTTY', 'ok   unknown ioctl is -ENOTTY' in log)
    check('fixture preflight has no failure',
          'preflight: ' in log and 'RESULT FAIL' not in log)
    check('fixture printed RESULT PASS', '[fbtest] RESULT PASS' in log)
    check('no kernel PANIC', 'PANIC' not in log.upper().replace('NO PANIC', ''))

    # ---- host side: the pixels -------------------------------------------
    if os.path.exists(shot_abs):
        w, h, px = read_ppm(shot_abs)
        check('screendump parsed (%dx%d)' % (w, h), w >= BLK_X + BLK_W and h >= BLK_Y + BLK_H)

        def at(x, y):
            o = (y * w + x) * 3
            return (px[o], px[o + 1], px[o + 2])

        bad_red = bad_white = bad_fill = 0
        first_bad = None
        for y in range(h):
            for x in range(w):
                c = at(x, y)
                inside = BLK_X <= x < BLK_X + BLK_W and BLK_Y <= y < BLK_Y + BLK_H
                ring = ((BLK_X - 1 <= x <= BLK_X + BLK_W and
                         BLK_Y - 1 <= y <= BLK_Y + BLK_H) and not inside)
                if inside:
                    if c != RED:
                        bad_red += 1
                        if first_bad is None:
                            first_bad = (x, y, c, 'red')
                elif ring:
                    if c != WHITE:
                        bad_white += 1
                        if first_bad is None:
                            first_bad = (x, y, c, 'white')
                elif c != FILL:
                    bad_fill += 1
                    if first_bad is None:
                        first_bad = (x, y, c, 'fill')
        check('the 200x100 block at (100,100) is exactly red',
              bad_red == 0, 'bad=%d first=%r' % (bad_red, first_bad))
        check('its 1 px border is exactly white', bad_white == 0,
              'bad=%d first=%r' % (bad_white, first_bad))
        check('every other pixel equals the marker fill colour',
              bad_fill == 0, 'bad=%d first=%r' % (bad_fill, first_bad))
        # reverse control: the pattern must NOT still be the old console content
        check('capture is not the stale text console (fill dominates)',
              at(5, 5) == FILL and at(w - 5, 5) == FILL)
    else:
        check('screendump written', False, SHOT)

    passed = sum(1 for _, ok, _ in checks if ok)
    for name, ok, detail in checks:
        print('  [%s] %s%s' % ('ok' if ok else 'FAIL', name,
                               ('  (%s)' % detail) if (detail and not ok) else ''))
    print('[fbdev] checks=%d ok=%d fail=%d' % (len(checks), passed, len(checks) - passed))
    print('[fbdev] RESULT:', 'PASS' if passed == len(checks) else 'FAIL')
    return 0 if passed == len(checks) else 1


if __name__ == '__main__':
    sys.exit(main())
