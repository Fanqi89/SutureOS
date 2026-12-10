/* StitchOS module: PS/2 keyboard scancode decoder (mbos_ prefix)
 * Ported from: MandelbrotOS (C:\Users\fanqi\Desktop\自研操作系统\MandelbrotOS\src\kernel\kbd.c,
 *              C:\Users\fanqi\Desktop\自研操作系统\MandelbrotOS\src\include\kernel\kbd.h)
 * Original license: MPL-2.0 (file-level copyleft; this file remains under MPL-2.0 terms)
 * Changes: keymap + shift state machine extracted into a pure decoder that
 *          takes injected scancodes instead of owning an IRQ; caps-lock case
 *          folding and E0-prefix retention added; irq_install_handler /
 *          gets()/cls() dependencies dropped (re-attach in phase 2 through
 *          moos_irq_register(33, ...)).
 */
#ifndef STITCH_MB_KBD_H
#define STITCH_MB_KBD_H

#include <stitch/types.h>

/* PS/2 controller ports (from MandelbrotOS kbd.h) */
#define MBOS_KBD_DATA     0x60u
#define MBOS_KBD_STAT     0x64u
#define MBOS_KBD_CMD      0x64u
#define MBOS_KBD_STAT_OBF 0x01u     /* output buffer full */

/* modifier bits kept in the decoder state (MandelbrotOS kbd.h) */
#define MBOS_KBD_SHIFT (1u << 0)
#define MBOS_KBD_CTRL  (1u << 1)
#define MBOS_KBD_ALT   (1u << 2)
#define MBOS_KBD_CAPS_BIT (1u << 3) /* SutureOS: caps state, for wl_keyboard */
#define MBOS_KBD_E0ESC (1u << 6)

#define MBOS_KBD_LSHIFT 0x2Au
#define MBOS_KBD_RSHIFT 0x36u
#define MBOS_KBD_CAPS   0x3Au

#define MBOS_KBD_IS_RELEASE(sc) (((sc) & 0x80u) != 0)
#define MBOS_KBD_IS_ESCAPE(sc)  ((sc) == 0xE0u)

/* Reset decoder state (shift/ctrl/alt/e0/caps). */
void mbos_kbd_init(void);

/* Feed one set-1 scancode; returns the ASCII character (0 = no character:
 * break codes, modifiers, caps toggle, unmapped keys). */
int mbos_kbd_decode(uint8_t scancode);

/* Polling read (source kbdhandler used the same two ports): returns the next
 * scancode, preferring the IRQ-fed ring and falling back to 0x60 when 0x64 bit0
 * says output-buffer-full, else -1.
 * Self test never calls it - it injects synthetic codes into the decoder. */
int mbos_kbd_poll(void);

/* first-N-keys diagnostics (serial log) */
void mbos_kbd_key_log_note(int sc, int ch);
uint32_t mbos_kbd_key_log_count(void);

/* ---- decoded-scancode mirror (the wl_keyboard event source) --------------
 * Every scancode that reaches mbos_kbd_decode() is also copied into a small
 * ring here, so kernel/ipc/wl_server.c can turn real PS/2 typing into
 * wl_keyboard.key events.  The decoder's return value is untouched, so
 * mbos_kbd_poll()'s caller (shell, GUI) keeps receiving exactly what it did
 * before: this is a copy, not a steal.  A full ring drops the newest code and
 * counts it in mbos_kbd_mirror_dropped(). */
#define MBOS_KBD_MIRROR_SIZE 64

void     mbos_kbd_mirror_reset(void);
int      mbos_kbd_mirror_pop(uint8_t *sc, uint32_t *tick);   /* 1 = one entry */
uint32_t mbos_kbd_mirror_dropped(void);

/* Current modifier state (MBOS_KBD_SHIFT | CTRL | ALT | CAPS), for
 * wl_keyboard.modifiers. */
uint32_t mbos_kbd_mod_state(void);

/* ---- injected scancodes (USB HID -> the PS/2 input path) ----------------
 * A USB boot keyboard (EHCI or xHCI, see kernel/drivers/usb_hid.c) is decoded
 * into set-1 make/break bytes - an E0 prefix is queued as its own byte - and
 * pushed here.  mbos_kbd_poll() drains this ring BEFORE it touches port 0x60,
 * so every consumer of the PS/2 path gets USB keys with no driver-specific
 * code: the shell's console_getc(), both GUI runners and the wl_keyboard
 * mirror (which copies whatever reaches mbos_kbd_decode()).
 *
 * The PS/2 path itself is untouched: with nothing injected this costs one
 * head/tail compare, and the injected bytes go through the very same decoder,
 * so shift/ctrl/caps handling, the E0 prefix and the Ctrl+<letter> folding all
 * behave identically for USB and PS/2 keys.
 *
 * A full ring drops the newest byte and counts it in
 * mbos_kbd_inject_dropped(); the pollers run every idle iteration / GUI frame,
 * so a keyboard cannot realistically outrun it. */
#define MBOS_KBD_INJECT_SIZE 64

void     mbos_kbd_inject_scancode(uint8_t sc);
uint32_t mbos_kbd_inject_dropped(void);

/* IRQ1 path: the handler drains 0x60 into a 64-byte scancode ring (so a burst
 * injected faster than the shell polls is no longer lost) and mbos_kbd_poll()
 * pops from it. Register with moos_irq_register(0x21, ...) and call
 * mbos_kbd_enable_irq() once IRQ1 can actually be delivered. */
void mbos_kbd_irq_handler(void);
void mbos_kbd_enable_irq(void);
uint32_t mbos_kbd_irq_count(void);
uint32_t mbos_kbd_dropped_count(void);
/* Fallback port reads taken because IRQ1 stopped delivering (0 = healthy),
 * and whether the interrupt currently owns the input path. */
uint32_t mbos_kbd_fallback_count(void);
int      mbos_kbd_irq_active(void);

/* boot-time self test (st_run("mandelbrot_kbd", ...)) */
void st_mbos_kbd_test(void);

#endif /* STITCH_MB_KBD_H */
