/* SutureOS module: USB HID (boot keyboard / boot mouse) - the class layer that
 * both host-controller drivers share.
 *
 * Provenance: written for SutureOS; no third-party HID decoder was copied.
 *   - the USB HID 1.11 class specification (boot-protocol report layouts:
 *     8-byte keyboard report = modifiers, reserved, 6 key codes; 3-byte mouse
 *     report = buttons, signed dx, signed dy) is the only report reference;
 *   - the HID usage ids are translated to PS/2 set-1 make/break scancodes with
 *     the table in usb_hid.c (the reverse of what a PC keyboard emits - the
 *     only reference is the set-1 table every PC keyboard uses);
 *   - USB 2.0 chapter 9 request sequencing and the HID class requests SET_IDLE
 *     (0x0A) / SET_PROTOCOL (0x0B) are issued by each controller driver through
 *     its own control-transfer path (usb_ehci.c for USB 2.0, usb_xhci.c for
 *     USB 3.x); this file never touches hardware.
 *
 * v0.72: the decoded input is no longer handed out as characters. Every boot
 * report is translated into the PS/2 input path instead:
 *     keyboard report -> set-1 make/break bytes -> mbos_kbd_inject_scancode()
 *     mouse report    -> mbos_mouse_inject_report()
 * so the shell, both GUI runners and the wl_keyboard mirror see USB input with
 * no driver-specific code, and a machine whose only keyboard is USB types
 * exactly like a PS/2 one (shift/ctrl/caps, the E0 prefix and the Ctrl+<letter>
 * folding all come from kernel/drivers/mb_kbd.c).
 *
 * This driver is polled, not interrupt driven: SutureOS owns no USB interrupt
 * route, so the shell idle loop and the GUI frame loops drive it.
 */
#ifndef STITCH_USB_HID_H
#define STITCH_USB_HID_H

#include <stitch/types.h>

#ifdef __cplusplus
extern "C" {
#endif

/* Event kinds handed out by usb_hid_poll(). */
#define USB_HID_EV_NONE   0
#define USB_HID_EV_KEY    1     /* a boot-keyboard key went down       */
#define USB_HID_EV_MOUSE  2     /* boot mouse moved and/or changed btn */

/* Device kinds reported by usb_hid_kind()/usb_hid_name(). */
#define USB_HID_KIND_NONE  0
#define USB_HID_KIND_KEY   1
#define USB_HID_KIND_MOUSE 2
#define USB_HID_KIND_OTHER 3    /* HID class, but not a boot kbd/mouse */

/* Number of device slots (index range accepted by usb_hid_name()/kind()). */
#define USB_HID_MAX_DEV    4

/* Byte size of the widest boot report this layer decodes, and of the
 * per-device duplicate-suppression state the caller owns. */
#define USB_HID_REPORT_MAX 8

/* Source tag for usb_hid_ingest_report(): only picks the serial-log prefix, so
 * "which controller delivered this key" stays visible in the log. */
#define USB_HID_SRC_EHCI   0
#define USB_HID_SRC_XHCI   1

typedef struct {
    int     kind;       /* USB_HID_EV_KEY / USB_HID_EV_MOUSE            */
    int     index;      /* device slot (matches usb_hid_name(i))        */
    uint8_t keycode;    /* HID usage id of the key that went down       */
    uint8_t mods;       /* boot keyboard modifier byte of that report   */
    char    ascii;      /* ASCII for that usage, 0 when not printable   */
    uint8_t buttons;    /* mouse: bit0 left, bit1 right, bit2 middle    */
    int8_t  dx;         /* mouse: signed movement                       */
    int8_t  dy;
} usb_hid_event_t;

/* Bring-up: scan/claim every EHCI root port that currently has a high-speed
 * HID device attached. Idempotent and lazy: usb_hid_poll()/usb_hid_scan() call
 * it on the first use, so a kernel that never calls usb_hid_init() explicitly
 * still gets working HID input. Returns the number of HID devices claimed.
 * (The xHCI driver keeps its own device list; see usb_xhci.h.) */
int usb_hid_init(void);

/* Hot-plug rescan: re-read every EHCI root port's PORTSC, acknowledge the
 * change bits, reset/enumerate newly connected high-speed HID devices and
 * release the slots of unplugged ones. Cheap (six MMIO reads) when nothing
 * changed. Returns the number of HID devices present afterwards. */
int usb_hid_scan(void);

/* 1 when at least one EHCI HID device is claimed. */
int usb_hid_present(void);

/* Number of claimed EHCI HID devices (0 when none). */
int usb_hid_count(void);

/* Pop one pending input event. Returns 1 when *out was filled, 0 when nothing
 * is pending (the devices were polled), -1 when no HID device exists.
 * `out` may be NULL to just drain. */
int usb_hid_poll(usb_hid_event_t *out);

/* Human readable identity of device `i`, e.g. "usb-kbd(addr=2,ep=0x81)";
 * returns "-" for an empty/invalid slot. */
const char *usb_hid_name(int i);

/* Device kind of slot `i` (USB_HID_KIND_*). */
int usb_hid_kind(int i);

/* Rate-limited idle hook for the shell main loop: polls one device per call
 * (round robin) and rescans the root ports every 16 calls. No-op (one
 * comparison) when no HID device was ever claimed. */
void usb_hid_idle(void);

/* ---- shared boot-report decoder (EHCI and xHCI call this) --------------
 * `rep`/`len` is one raw boot report of a device of `kind`. `last` and
 * `last_buttons` are the caller-owned duplicate-suppression state (a boot
 * keyboard re-sends the whole key set on every change, so a key is "pressed"
 * when it appears now and did not appear in the previous report).
 *
 * Side effects: set-1 make/break bytes are queued with
 * mbos_kbd_inject_scancode(), mouse state is handed to
 * mbos_mouse_inject_report(), and one rate-limited serial line per event is
 * printed. Returns the number of injected PS/2 scancode bytes (0 when the
 * report carried no change). */
int usb_hid_ingest_report(int src, int kind, int index,
                          const uint8_t *rep, uint32_t len,
                          uint8_t last[USB_HID_REPORT_MAX],
                          uint8_t *last_buttons);

/* Last decoded event (independent of the queue), for `usbinfo`. Returns 0 when
 * no event has ever been decoded. */
int usb_hid_last_event(usb_hid_event_t *out);

#ifdef __cplusplus
}
#endif

#endif /* STITCH_USB_HID_H */
