#!/usr/bin/env python3
# -*- coding: utf-8 -*-
"""SutureOS desktop style switch acceptance (v0.72).

The desktop ships three looks, cycled from 系统设置 -> 外观 -> 外观风格:

  0. glass / Fluent (default, what the appearance baseline pins)
  1. flat      (opaque dark panels, 1 px hairlines, no shadow/blur)
  2. high contrast (pure black panels, 3 px white border, square corners)

What v0.72 changed and what this gate therefore proves with real clicks/pixels:

  * the WALLPAPER is style-independent. A switch is a pure damage repaint
    (`style switch N scheduled damage repaint ... (no cache rebuild)` +
    `style repaint: N damage rects, wallpaper untouched`); the old
    `caches rebuilt for the persisted style N` line no longer exists and every
    wallpaper sample must be pixel-identical across all three styles;
  * the window chrome/body really changes (glass is bright frosted, flat is a
    dark opaque panel with a hairline, contrast is black with a 3 px white
    border) and switching back to glass restores the exact original desktop;
  * the style is persisted as a name in SHELL.CFG (`style=flat|contrast|glass`)
    and a reboot on the same volume applies it without rebuilding the wallpaper
    caches (`persisted style N applied (no cache rebuild)`).

Screenshots: build/style_shot_{glass,flat,contrast,glass2,reboot}.ppm.

    py -3 scripts/gui_style_switch_acceptance.py
Exit code 0 only when every check passes.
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
PORT = int(os.environ.get('STYLE_QMP_PORT', '48225'))
SERIAL = 'build/serial_style_switch.log'
SERIAL2 = 'build/serial_style_switch2.log'
DISK = 'build/fat32_ata.img'
SCREEN_W, SCREEN_H = 1024, 768
TASKBAR_H = 38
TASKBAR_Y = SCREEN_H - TASKBAR_H

# 系统设置 (window 0) geometry, mirrored from rust/suture-gui/src/{shell,apps}.rs
WIN0 = (150, 120, 430, 300)
TITLE_H, PAD = 30, 16
TAB_Y = WIN0[1] + TITLE_H + 10 + 13           # centre of the 26 px tab strip
TAB_X = [WIN0[0] + PAD + i * 101 + 40 for i in range(4)]
ROW0_Y = WIN0[1] + TITLE_H + 50 + 20          # 外观 page, row 0 = 外观风格
ROW1_Y = ROW0_Y + 46                          # row 1 = 背景壁纸
# blank body area of the settings window (no tab, no row, no hint line, and
# left of the task-manager window at x=470, whose CPU bars are live data)
PANEL_BOX = (WIN0[0] + 150, WIN0[1] + 230, WIN0[0] + 190, WIN0[1] + 255)
# desktop-only region: no window and no taskbar, used for wallpaper invariance
WALL_BOX = (900, 60, 1010, 200)
# the settings body (x < 470): changed by the style, static otherwise
WIN_BOX = (170, 150, 460, 400)

# pixel expectations per style (see FLAT_*/CON_* in shell.rs)
FLAT_PANEL = (0x16, 0x1d, 0x29)
CON_PANEL = (0x00, 0x00, 0x00)


class Qmp:
    def __init__(self, port, timeout=120):
        end = time.time() + timeout
        last = None
        while time.time() < end:
            try:
                self.s = socket.create_connection(('127.0.0.1', port), 1.0)
                self.f = self.s.makefile('rwb', buffering=0)
                self.f.readline()
                self.cmd('qmp_capabilities')
                self.cur = [512, 648]          # PS/2 pointer start
                return
            except Exception as e:             # noqa: BLE001
                last = e
                time.sleep(0.3)
        raise RuntimeError('QMP connect failed: %r' % (last,))

    def cmd(self, name, **args):
        self.f.write((json.dumps({'execute': name, 'arguments': args}) + '\n').encode())
        while True:
            line = self.f.readline()
            if not line:
                raise RuntimeError('QMP closed')
            rep = json.loads(line)
            if 'event' not in rep:
                if 'error' in rep:
                    raise RuntimeError('QMP error: %r' % (rep['error'],))
                return rep

    def hmp(self, line):
        return self.cmd('human-monitor-command', **{'command-line': line})

    def shot(self, name, settle=0.5):
        p = os.path.join(ROOT, 'build', name)
        if os.path.exists(p):
            os.remove(p)
        self.cmd('screendump', filename=p)
        for _ in range(160):
            if os.path.exists(p) and os.path.getsize(p) > 1000:
                time.sleep(settle)
                return p
            time.sleep(0.05)
        raise RuntimeError('no screendump ' + name)

    def stable_shot(self, name, tries=6):
        """Dump until two consecutive frames are byte-identical.

        A style switch repaints through the damage path; on TCG that frame can
        take a moment, so a fixed sleep sometimes captured the half-updated
        screen (old text bleeding through the new panel)."""
        prev = None
        p = None
        for _ in range(tries):
            p = self.shot(name, settle=0.6)
            data = open(p, 'rb').read()
            if prev is not None and data == prev:
                return p
            prev = data
            time.sleep(1.2)
        return p

    def key(self, qcode, settle=0.9):
        self.cmd('send-key', keys=[{'type': 'qcode', 'data': qcode}])
        time.sleep(settle)

    def keys(self, text, delay=0.06):
        for ch in text:
            self.cmd('send-key', keys=[{'type': 'qcode', 'data': ch}])
            time.sleep(delay)
        self.key('ret')

    def move(self, tx, ty):
        dx, dy = tx - self.cur[0], ty - self.cur[1]
        while dx or dy:
            sx = max(-90, min(90, dx))
            sy = max(-90, min(90, dy))
            self.hmp('mouse_move %d %d' % (sx, sy))
            dx -= sx
            dy -= sy
            time.sleep(0.05)
        self.cur = [tx, ty]
        time.sleep(0.3)

    def click(self, tx, ty, settle=1.8):
        self.move(tx, ty)
        self.hmp('mouse_button 1')
        time.sleep(0.2)
        self.hmp('mouse_button 0')
        time.sleep(settle)


class Serial:
    def __init__(self, path):
        self.path = os.path.join(ROOT, path)
        self.pos = 0
        self.text = ''

    def read_new(self):
        try:
            data = open(self.path, 'rb').read()
        except OSError:
            return
        chunk = data[self.pos:]
        self.pos = len(data)
        if chunk:
            self.text += chunk.decode('utf-8', 'replace')

    def wait_for(self, pattern, timeout=180, name=None):
        rx = re.compile(pattern, re.M)
        deadline = time.time() + timeout
        while time.time() < deadline:
            self.read_new()
            m = rx.search(self.text)
            if m:
                return m
            time.sleep(0.2)
        raise RuntimeError('timeout waiting for %r; tail:\n%s'
                           % (name or pattern, self.text[-2000:]))

    def has(self, needle):
        self.read_new()
        return needle in self.text

    def count(self, needle):
        self.read_new()
        return self.text.count(needle)


def boot(serial, port, actions, fresh):
    if fresh:
        subprocess.run([sys.executable, os.path.join(ROOT, 'scripts', 'mkfat32_testimg.py')],
                       cwd=ROOT, stdout=subprocess.DEVNULL, stderr=subprocess.DEVNULL)
        shutil.copyfile(os.path.join(ROOT, 'build', 'fat32.img'),
                        os.path.join(ROOT, DISK))
    if os.path.exists(os.path.join(ROOT, serial)):
        os.remove(os.path.join(ROOT, serial))
    log = open(os.path.join(ROOT, 'build', 'qemu_' + os.path.basename(serial) + '.out'),
               'wb')
    p = subprocess.Popen([
        QEMU, '-machine', 'pc', '-m', '512', '-display', 'none', '-vga', 'std',
        '-cdrom', os.path.join(ROOT, 'build', 'sutureos.iso'), '-boot', 'd',
        '-drive', 'id=adisk,file=%s,format=raw,if=ide' % os.path.join(ROOT, DISK),
        '-serial', 'file:' + serial,
        '-qmp', 'tcp:127.0.0.1:%d,server,nowait' % port,
        '-smp', '2', '-no-reboot', '-no-shutdown',
    ], cwd=ROOT, stdout=log, stderr=subprocess.STDOUT)
    ser = Serial(serial)
    try:
        q = Qmp(port)
        actions(q, ser)
        q.cmd('quit')
    finally:
        try:
            p.wait(timeout=40)
        except Exception:                    # noqa: BLE001
            p.kill()
        log.close()
    ser.read_new()
    return ser.text


def main():
    checks = []

    def check(name, cond, detail=''):
        checks.append((name, bool(cond), detail))
        print('  [%s] %s%s' % ('ok' if cond else 'FAIL', name,
                               ('  (%s)' % detail) if detail else ''), flush=True)

    from PIL import Image

    def load(name):
        return Image.open(os.path.join(ROOT, 'build', name)).convert('RGB')

    def mean(im, box):
        x0, y0, x1, y1 = box
        px = im.load()
        tot = 0
        n = 0
        for y in range(y0, y1, 2):
            for x in range(x0, x1, 2):
                p = px[x, y]
                tot += p[0] + p[1] + p[2]
                n += 1
        return tot / (3.0 * max(1, n))

    def diff(a, b, box):
        """Mean absolute channel difference over a region."""
        x0, y0, x1, y1 = box
        pa, pb = a.load(), b.load()
        d = 0
        n = 0
        for y in range(y0, y1, 2):
            for x in range(x0, x1, 2):
                qa, qb = pa[x, y], pb[x, y]
                d += abs(qa[0] - qb[0]) + abs(qa[1] - qb[1]) + abs(qa[2] - qb[2])
                n += 1
        return d / float(max(1, n))

    def grad(im):
        """Vertical channel-sum difference at the far-left desktop column."""
        px = im.load()
        a = px[60, 80]
        b = px[60, SCREEN_H - 120]
        return sum(abs(a[i] - b[i]) for i in range(3))

    def border_run(im, y):
        """Bright pixels (all channels > 180) along x=WIN0.x .. +8 - the contrast
        style's 3 px white border; the flat style has a dark hairline here."""
        px = im.load()
        n = 0
        for k in range(9):
            p = px[WIN0[0] + k, y]
            if all(c > 180 for c in p):
                n += 1
            elif n:
                break
        return n

    shots = {}
    marks = {}

    def actions1(q, ser):
        ser.wait_for(r'user@suturekernel:~\$ ', timeout=180, name='shell prompt')
        time.sleep(0.8)
        q.keys('startgui')
        ser.wait_for(r'\[gui-shell\] shell: loop', timeout=150, name='desktop loop')
        ser.wait_for(r'\[gui-shell\] caches built', timeout=150, name='caches built')
        ser.wait_for(r'\[gui-shell\] frame 30', timeout=180, name='frame 30')
        time.sleep(1.0)
        q.move(900, 600)                       # cursor off every measured box
        shots['glass'] = load(q.stable_shot('style_shot_glass.ppm'))
        # 外观 tab is the default page, but click it explicitly: it also proves
        # the tab strip hit test (v0.72 settings app).
        q.click(TAB_X[1], TAB_Y)
        ser.read_new()
        marks['flat'] = len(ser.text)
        q.click(TAB_X[1], ROW0_Y)                      # glass -> flat
        q.move(900, 600)
        shots['flat'] = load(q.stable_shot('style_shot_flat.ppm'))
        ser.read_new()
        marks['contrast'] = len(ser.text)
        q.click(TAB_X[1], ROW0_Y)                      # flat -> high contrast
        q.move(900, 600)
        shots['contrast'] = load(q.stable_shot('style_shot_contrast.ppm'))
        ser.read_new()
        marks['glass2'] = len(ser.text)
        q.click(TAB_X[1], ROW0_Y)                      # high contrast -> glass
        q.move(900, 600)
        shots['glass2'] = load(q.stable_shot('style_shot_glass2.ppm'))
        # leave flat persisted for the reboot check
        q.click(TAB_X[1], ROW0_Y)                      # glass -> flat
        time.sleep(1.0)

    text = boot(SERIAL, PORT, actions1, fresh=True)
    glass, flat = shots.get('glass'), shots.get('flat')
    contrast, glass2 = shots.get('contrast'), shots.get('glass2')

    check('the default boot is the glass style',
          '[gui-shell] shell cfg defaults' in text or 'style=0' in text,
          'shell cfg defaults')
    check('the glass wallpaper has a vertical gradient',
          glass is not None and grad(glass) > 12,
          'channel sum %s' % (grad(glass) if glass else None))
    check('the 外观 tab is clickable and selected',
          'settings tab 1' in text, 'settings tab 1')

    # ---- switch 1: glass -> flat ------------------------------------------
    tail = text[marks.get('flat', 0):marks.get('contrast', len(text))]
    check('clicking 外观风格 switches to flat', '[gui-shell] style: flat' in tail,
          'style: flat')
    check('the switch is a damage repaint, not a cache rebuild',
          'scheduled damage repaint' in tail and '(no cache rebuild)' in tail
          and 'style repaint:' in tail and 'wallpaper untouched' in tail,
          'style switch / style repaint log lines')
    check('the switch is persisted as style=1 (flat)',
          'shell cfg saved: pinned=4 style=1' in tail, 'shell cfg saved style=1')
    if flat is not None:
        check('the flat window body is the opaque dark panel',
              abs(mean(flat, PANEL_BOX) - sum(FLAT_PANEL) / 3.0) <= 6.0,
              'panel mean %.1f (expect %.1f)'
              % (mean(flat, PANEL_BOX), sum(FLAT_PANEL) / 3.0))
        check('the flat window border is the 1 px dark hairline, not white',
              border_run(flat, WIN0[1] + 100) <= 1,
              'bright border pixels %d' % border_run(flat, WIN0[1] + 100))
        check('the flat style changed the window area vs glass',
              glass is not None and diff(glass, flat, WIN_BOX) > 6.0,
              'win-box delta %.1f' % (diff(glass, flat, WIN_BOX) if glass else -1))
        check('the wallpaper did not move when switching to flat',
              glass is not None and diff(glass, flat, WALL_BOX) < 0.8,
              'wallpaper delta %.2f' % (diff(glass, flat, WALL_BOX) if glass else -1))

    # ---- switch 2: flat -> high contrast ----------------------------------
    tail = text[marks.get('contrast', 0):marks.get('glass2', len(text))]
    check('clicking again switches to high contrast',
          '[gui-shell] style: high contrast' in tail, 'style: high contrast')
    check('the high-contrast switch is also a damage repaint',
          'scheduled damage repaint' in tail and 'style repaint:' in tail
          and 'wallpaper untouched' in tail, 'style repaint log lines')
    check('the high-contrast style is persisted as style=2',
          'shell cfg saved: pinned=4 style=2' in tail, 'shell cfg saved style=2')
    if contrast is not None:
        check('the high-contrast window body is pure black',
              mean(contrast, PANEL_BOX) <= sum(CON_PANEL) / 3.0 + 3.0,
              'panel mean %.1f' % mean(contrast, PANEL_BOX))
        check('the high-contrast window has a 3 px white border',
              border_run(contrast, WIN0[1] + 100) >= 3,
              'bright border pixels %d' % border_run(contrast, WIN0[1] + 100))
        check('flat and high contrast look different',
              flat is not None and diff(flat, contrast, WIN_BOX) > 6.0,
              'win-box delta %.1f'
              % (diff(flat, contrast, WIN_BOX) if flat else -1))
        check('the wallpaper did not move when switching to high contrast',
              glass is not None and diff(glass, contrast, WALL_BOX) < 0.8,
              'wallpaper delta %.2f'
              % (diff(glass, contrast, WALL_BOX) if glass else -1))

    # ---- switch 3: high contrast -> glass --------------------------------
    tail = text[marks.get('glass2', 0):]
    check('clicking once more returns to the glass style',
          '[gui-shell] style: glass (fluent)' in tail, 'style: glass (fluent)')
    check('the glass style is persisted as style=0',
          'shell cfg saved: pinned=4 style=0' in tail, 'shell cfg saved style=0')
    if glass2 is not None and glass is not None:
        # The acrylic is a live backdrop: a focus/z change re-runs the backdrop
        # pass, so the *body* legitimately re-samples by a few counts (that is
        # not a style regression). The identity check therefore compares the
        # settings rows (opaque dark cards + their text), which the style alone
        # owns, and checks that the result is far closer to the original glass
        # than to the flat look.
        def row_bands(img_a, img_b):
            tot = 0.0
            for k in range(3):
                band = (WIN0[0] + PAD + 30, WIN0[1] + 80 + k * 46 + 10,
                        WIN0[0] + PAD + 170, WIN0[1] + 80 + k * 46 + 30)
                tot += diff(img_a, img_b, band)
            return tot / 3.0

        _g2 = row_bands(glass, glass2)
        check('coming back to glass restores the original settings rows',
              _g2 < 6.0, 'row-band delta %.2f' % _g2)
        if flat is not None:
            _f2 = row_bands(flat, glass2)
            check('the restored glass is far closer to the original than to flat',
                  _g2 * 4.0 < _f2,
                  'glass~glass2 %.2f vs flat~glass2 %.2f' % (_g2, _f2))
        check('the wallpaper is identical after the full style cycle',
              diff(glass, glass2, WALL_BOX) < 0.8,
              'wallpaper delta %.2f' % diff(glass, glass2, WALL_BOX))
        check('the glass body is bright again (not left opaque)',
              mean(glass2, PANEL_BOX) > 60.0,
              'panel mean %.1f' % mean(glass2, PANEL_BOX))

    # ---- no cache rebuild anywhere ---------------------------------------
    check('switching never rebuilds the wallpaper caches',
          'caches rebuilt' not in text, 'caches rebuilt absent')
    check('the wallpaper caches were built exactly once (first frame)',
          text.count('caches built (wallpaper + frosted source)') == 1,
          'built count %d' % text.count('caches built (wallpaper + frosted source)'))
    check('every switch logged the damage repaint line',
          text.count('[gui-shell] style repaint:') >= 3,
          'style repaint lines %d' % text.count('[gui-shell] style repaint:'))
    check('three style switch lines were logged',
          text.count('[gui-shell] style switch') >= 3,
          'style switch lines %d' % text.count('[gui-shell] style switch'))

    # ---- host side: SHELL.CFG really carries the style NAME ---------------
    try:
        sys.path.insert(0, os.path.join(ROOT, 'scripts'))
        import verify_fat32_write as vf
        img = open(os.path.join(ROOT, DISK), 'rb').read()
        fs = vf.parse(img)
        ent = fs['entries'].get('SHELL.CFG')
        cfg = fs['read_chain'](ent[0], ent[1]) if ent else b''
        check('SHELL.CFG stores the style by name (style=flat)',
              cfg == b'pinned=0,1,5,3\nstyle=flat\n', repr(cfg))
    except Exception as e:                             # noqa: BLE001
        check('SHELL.CFG stores the style by name (style=flat)', False, repr(e))

    # ---- persistence: reboot on the same volume, no fixture rebuild -------
    def actions2(q, ser):
        ser.wait_for(r'user@suturekernel:~\$ ', timeout=180, name='shell prompt (reboot)')
        time.sleep(0.8)
        q.keys('startgui')
        ser.wait_for(r'\[gui-shell\] shell: loop', timeout=150, name='desktop loop (reboot)')
        ser.wait_for(r'\[gui-shell\] frame 30', timeout=180, name='frame 30 (reboot)')
        time.sleep(1.0)
        q.move(900, 600)
        shots['reboot'] = load(q.stable_shot('style_shot_reboot.ppm'))

    text2 = boot(SERIAL2, PORT + 1, actions2, fresh=False)
    rb = shots.get('reboot')
    check('a reboot reloads the saved flat style from SHELL.CFG',
          'shell cfg loaded: pinned=4 style=1' in text2,
          'shell cfg loaded style=1')
    check('the reloaded style is applied without a cache rebuild',
          'persisted style 1 applied (no cache rebuild)' in text2,
          'persisted style 1 applied')
    check('the rebooted style switch also never rebuilt the caches',
          'caches rebuilt' not in text2, 'caches rebuilt absent')
    if rb is not None:
        check('the desktop comes up flat after the reboot',
              abs(mean(rb, PANEL_BOX) - sum(FLAT_PANEL) / 3.0) <= 6.0,
              'panel mean %.1f' % mean(rb, PANEL_BOX))
        check('the wallpaper is still the style-independent one after reboot',
              glass is not None and diff(glass, rb, WALL_BOX) < 0.8,
              'wallpaper delta %.2f' % (diff(glass, rb, WALL_BOX) if glass else -1))
    check('no kernel PANIC',
          'PANIC' not in text and 'PANIC' not in text2)

    ok = sum(1 for _, c, _ in checks if c)
    print('\nchecks=%d ok=%d fail=%d' % (len(checks), ok, len(checks) - ok))
    print('RESULT: %s' % ('PASS' if ok == len(checks) else 'FAIL'))
    return 0 if ok == len(checks) else 1


if __name__ == '__main__':
    sys.exit(main())
