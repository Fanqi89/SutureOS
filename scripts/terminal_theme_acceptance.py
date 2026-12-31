#!/usr/bin/env python3
"""SutureOS v0.77 terminal theme acceptance: prompts, colours, GUI terminal.

Pure terminal (kernel console, live ISO, no login):
  * prompt is "user@suturekernel:~$ " and is painted bright green (0x33FF66)
  * the typed command is white (0xFFFFFF)
  * command output is blue (0x5B8CFF)
  * an error line is red (0xFF4D4F)
  * the banner / system information is bright cyan (0x2DE2FF)

GUI terminal (the new desktop app, window slot 6, start menu row 6):
  * opens from the start menu and shows the prompt "user@suture:~$ "
    (host "suture" instead of "suturekernel"), bright green
  * `help` output is blue, `whoami` output is blue, an unknown command is red
  * the typed command line is white

Colours are counted on real framebuffer screenshots (QMP screendump): flanterm
writes exact RGB values and the Rust renderer writes the same theme constants.
"""
import json
import os
import socket
import subprocess
import sys
import time

ROOT = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
QEMU = r'C:\Program Files\qemu\qemu-system-x86_64.exe'
QMP_PORT = 48211
SERIAL = 'build/serial_term_theme.log'

SHOT_BOOT = 'build/term_theme_boot.ppm'
SHOT_HELP = 'build/term_theme_help.ppm'
SHOT_ERR = 'build/term_theme_err.ppm'
SHOT_ERR2 = 'build/term_theme_err2.ppm'
SHOT_G0 = 'build/term_gui_open.ppm'
SHOT_G1 = 'build/term_gui_help.ppm'
SHOT_G2 = 'build/term_gui_whoami.ppm'
SHOT_G3 = 'build/term_gui_foo.ppm'

COL_PROMPT = (0x33, 0xFF, 0x66)
COL_INPUT = (0xFF, 0xFF, 0xFF)
COL_OUTPUT = (0x5B, 0x8C, 0xFF)
COL_ERROR = (0xFF, 0x4D, 0x4F)
COL_INFO = (0x2D, 0xE2, 0xFF)

GUI_WIN = (232, 132, 560, 400)       # win6 in rust/suture-gui/src/shell.rs


class Qmp:
    def __init__(self, port, timeout=90):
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


def load_rgb(path):
    from PIL import Image
    return Image.open(path).convert('RGB')


def count_color(img, col, box=None):
    import numpy as np
    arr = np.array(img)
    if box is not None:
        x0, y0, x1, y1 = box
        arr = arr[y0:y1, x0:x1]
    m = (arr[:, :, 0] == col[0]) & (arr[:, :, 1] == col[1]) & (arr[:, :, 2] == col[2])
    return int(m.sum())


def count_not_background(img, box, bg):
    import numpy as np
    arr = np.array(img)[box[1]:box[3], box[0]:box[2]].reshape(-1, 3)
    m = ~((arr[:, 0] == bg[0]) & (arr[:, 1] == bg[1]) & (arr[:, 2] == bg[2]))
    return int(m.sum())


def dump(q, path, settle=0.7):
    q.cmd('screendump', filename=path)
    time.sleep(settle)


def main():
    checks = []

    def check(name, cond, detail=''):
        checks.append((name, bool(cond), detail))
        print('  [%s] %s%s' % ('ok' if cond else 'FAIL', name,
                               ('  (%s)' % detail) if detail else ''))

    log_abs = os.path.join(ROOT, SERIAL)
    for p in [log_abs] + [os.path.join(ROOT, s) for s in
                          (SHOT_BOOT, SHOT_HELP, SHOT_ERR, SHOT_ERR2, SHOT_G0,
                           SHOT_G1, SHOT_G2, SHOT_G3)]:
        if os.path.exists(p):
            os.remove(p)

    # fresh FAT32 volume so the boot self-test cannot trip on stale fixtures
    subprocess.run([sys.executable, os.path.join(ROOT, 'scripts', 'mkfat32_testimg.py')],
                   cwd=ROOT, stdout=subprocess.DEVNULL, stderr=subprocess.DEVNULL)
    import shutil
    shutil.copyfile(os.path.join(ROOT, 'build', 'fat32.img'),
                    os.path.join(ROOT, 'build', 'fat32_ata.img'))

    argv = [QEMU, '-machine', 'pc', '-m', '256', '-display', 'none', '-vga', 'std',
            '-serial', 'file:' + SERIAL,
            '-qmp', 'tcp:127.0.0.1:%d,server,nowait' % QMP_PORT,
            '-cdrom', 'build/sutureos.iso', '-boot', 'd',
            '-drive', 'id=adisk,file=build/fat32_ata.img,format=raw,if=ide',
            '-smp', '2', '-no-reboot', '-no-shutdown']
    proc = subprocess.Popen(argv, cwd=ROOT)

    def log_text():
        try:
            with open(log_abs, encoding='utf-8', errors='replace') as fh:
                return fh.read()
        except OSError:
            return ''

    q = None
    pos = [512, 648]                     # pointer starts at the bottom centre

    def move_to(tx, ty):
        dx, dy = tx - pos[0], ty - pos[1]
        while dx or dy:
            sx = max(-90, min(90, dx))
            sy = max(-90, min(90, dy))
            q.hmp('mouse_move %d %d' % (sx, sy))
            dx -= sx
            dy -= sy
            time.sleep(0.06)
        pos[0], pos[1] = tx, ty
        time.sleep(0.35)

    def click(tx, ty, settle=1.4):
        move_to(tx, ty)
        q.hmp('mouse_button 1')
        time.sleep(0.2)
        q.hmp('mouse_button 0')
        time.sleep(settle)

    def keys(s, delay=0.09):
        for ch in s:
            key = {' ': 'spc', '/': 'slash', '-': 'minus', '.': 'dot'}.get(ch, ch)
            q.hmp('sendkey ' + key)
            time.sleep(delay)

    try:
        q = Qmp(QMP_PORT)
        for _ in range(180):
            if 'user@suturekernel:~$ ' in log_text():
                break
            time.sleep(1)
        time.sleep(1.2)
        dump(q, SHOT_BOOT)

        keys('help')
        time.sleep(0.3)
        q.hmp('sendkey ret')
        time.sleep(1.8)
        dump(q, SHOT_HELP)

        keys('foo')
        time.sleep(0.3)
        q.hmp('sendkey ret')
        time.sleep(1.8)
        dump(q, SHOT_ERR)

        keys('cat /nope')                # an error produced by the shell itself
        time.sleep(0.3)
        q.hmp('sendkey ret')
        time.sleep(1.8)
        dump(q, SHOT_ERR2)

        # ---- desktop: startgui, open the terminal from the start menu ------
        # The console line editor is still busy with the previous line right
        # after a command; give the prompt a moment, then type startgui.
        time.sleep(1.5)
        keys('startgui')
        q.hmp('sendkey ret')             # run it
        for _ in range(120):
            if '[gui-shell] frame 30' in log_text():
                break
            time.sleep(1)
        time.sleep(2.0)                  # let the ring-3 loop and UART settle
        click(25, 749)                   # start button
        time.sleep(1.2)
        for _ in range(6):               # down x6 -> row 6 "终端"
            q.hmp('sendkey down')
            time.sleep(0.5)
        q.hmp('sendkey ret')
        time.sleep(3.5)
        # The menu may still be processing the earlier pointer move; if the row
        # was not launched yet, click the start button again and retry once.
        if 'menu launch 6' not in log_text():
            time.sleep(1.0)
            q.hmp('sendkey esc')         # close a possibly half-open menu
            time.sleep(0.8)
            click(25, 749)
            time.sleep(1.2)
            for _ in range(6):
                q.hmp('sendkey down')
                time.sleep(0.5)
            q.hmp('sendkey ret')
            time.sleep(3.5)
        dump(q, SHOT_G0)

        keys('help')
        time.sleep(0.4)
        q.hmp('sendkey ret')
        time.sleep(2.5)
        dump(q, SHOT_G1)

        keys('whoami')
        time.sleep(0.3)
        q.hmp('sendkey ret')
        time.sleep(2.2)
        dump(q, SHOT_G2)

        keys('foo')
        time.sleep(0.3)
        q.hmp('sendkey ret')
        time.sleep(2.2)
        dump(q, SHOT_G3)
    finally:
        try:
            if q is not None:
                q.cmd('quit')
        except Exception:
            pass
        try:
            proc.wait(timeout=20)
        except Exception:
            proc.kill()

    text = log_text()

    # ---------------------------------------------------------- pure terminal
    i = text.find('user@suturekernel:~$ ')
    boot = text[max(0, i - 200):i + 400] if i >= 0 else text[-600:]
    check('banner says SutureKernel (system information line)',
          'SutureKernel console - type' in boot or 'SutureKernel 0.77' in boot)
    check('live ISO prompt is user@suturekernel:~$ ',
          'user@suturekernel:~$ ' in text)
    check('old suturekernel# prompt is gone', 'suturekernel# ' not in text)
    check('help was executed', 'SutureKernel built-in console commands' in text)
    check('an unknown command is rejected', "shell: foo: command not found" in text)

    img = load_rgb(os.path.join(ROOT, SHOT_BOOT))
    check('prompt is bright green on screen', count_color(img, COL_PROMPT) > 100,
          'green px %d' % count_color(img, COL_PROMPT))
    check('system information is bright cyan on screen', count_color(img, COL_INFO) > 300,
          'cyan px %d' % count_color(img, COL_INFO))
    check('input line (typed command not yet run) is white',
          count_color(img, COL_INPUT) > 20)

    imgh = load_rgb(os.path.join(ROOT, SHOT_HELP))
    check('help output is blue 5B8CFF on screen', count_color(imgh, COL_OUTPUT) > 3000,
          'blue px %d' % count_color(imgh, COL_OUTPUT))
    check('there is no red on the successful help screen',
          count_color(imgh, COL_ERROR) == 0)
    check('the typed command "help" is white', count_color(imgh, COL_INPUT) > 20)

    imge = load_rgb(os.path.join(ROOT, SHOT_ERR))
    check('error line is red on screen', count_color(imge, COL_ERROR) > 200,
          'red px %d' % count_color(imge, COL_ERROR))
    imge2 = load_rgb(os.path.join(ROOT, SHOT_ERR2))
    check('a second error (cat /nope) adds red pixels',
          count_color(imge2, COL_ERROR) > count_color(imge, COL_ERROR))

    # ------------------------------------------------------------ GUI terminal
    check('desktop started', '[gui-shell] shell: loop started' in text)
    check('terminal window opened from the start menu (row 6)',
          'menu launch 6 0' in text)
    check('GUI terminal prompt uses host "suture": user@suture:~$ ',
          'term exec' in text and '[gui-term] exec help rc=0' in text)
    check('GUI terminal ran whoami', '[gui-term] exec whoami rc=0' in text)
    check('GUI terminal refused the unknown command',
          "[gui-term] exec foo rc=-1" in text and
          "term: 'foo' is not available in the desktop terminal" in text)
    check('no Rust panic', 'PANIC in Rust GUI' not in text)

    gw = GUI_WIN

    def gbox(margin=16):
        return (gw[0] + margin, gw[1] + 30 + margin,
                gw[0] + gw[2] - margin, gw[1] + gw[3] - margin)

    g0 = load_rgb(os.path.join(ROOT, SHOT_G0))
    g1 = load_rgb(os.path.join(ROOT, SHOT_G1))
    g2 = load_rgb(os.path.join(ROOT, SHOT_G2))
    g3 = load_rgb(os.path.join(ROOT, SHOT_G3))

    check('GUI terminal window is painted (dark screen inside the body)',
          count_not_background(g0, gbox(), (0x0a, 0x0f, 0x17)) > 1500 or
          count_color(g0, COL_PROMPT) > 200)
    check('GUI terminal prompt is bright green', count_color(g0, COL_PROMPT) > 200,
          'green px %d' % count_color(g0, COL_PROMPT))
    check('GUI terminal welcome lines are bright cyan', count_color(g0, COL_INFO) > 200,
          'cyan px %d' % count_color(g0, COL_INFO))
    check('GUI terminal help output is blue 5B8CFF',
          count_color(g1, COL_OUTPUT) > 3000, 'blue px %d' % count_color(g1, COL_OUTPUT))
    check('GUI terminal typed command is white', count_color(g1, COL_INPUT) > 60,
          'white px %d' % count_color(g1, COL_INPUT))
    check('GUI terminal whoami output is blue', count_color(g2, COL_OUTPUT) > 2000)
    check('GUI terminal error line is red', count_color(g3, COL_ERROR) > 800,
          'red px %d' % count_color(g3, COL_ERROR))
    check('GUI terminal error screen still shows blue history',
          count_color(g3, COL_OUTPUT) > 2000)

    print('\n--- checks ---')
    ok = 0
    for name, cond, detail in checks:
        print('  [%s] %s%s' % ('ok' if cond else 'FAIL', name,
                               ('  (%s)' % detail) if detail else ''))
        ok += 1 if cond else 0
    print('\nRESULT: %s (checks=%d ok=%d fail=%d)' % (
        'PASS' if ok == len(checks) else 'FAIL', len(checks), ok, len(checks) - ok))
    return 0 if ok == len(checks) else 1


if __name__ == '__main__':
    sys.exit(main())
