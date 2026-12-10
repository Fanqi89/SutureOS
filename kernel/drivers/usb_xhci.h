/* SutureOS module: xHCI (USB 3.x) host controller driver - PCI enumeration,
 * controller reset, command/event rings, ERST, DCBAA, interrupter, Enable Slot,
 * root-port reset, Address Device (Block-Set-Address two-pass), Configure
 * Endpoint, and polled boot-keyboard / boot-mouse interrupt-IN transfers.
 *
 * Provenance: written for SutureOS (GPL-3.0). References used, no code copied:
 *   - the xHCI 1.1 specification (register map, TRB formats, ring/ERST/DCBAA
 *     layout, command completion and transfer event layouts);
 *   - Linux drivers/usb/host/xhci.h + xhci-ring.c as a *field layout check*
 *     for TRB bits (TRB type in bits 15:10, IDT bit 6, DIR_IN bit 16, TRT in
 *     bits 17:16, CErr in bits 2:1, slot context / endpoint context dwords);
 *   - the local skill "xhci-usb3-controller-bringup", whose pitfalls are
 *     followed verbatim (inline Setup TRB with IDT, doorbell DB target in the
 *     low byte, ERDP.EHB write-1-to-clear, Configure Endpoint retry without
 *     EP0, CErr shifted, SS byte as an exponent, bounded instrumented waits).
 *
 * Design notes
 *   - Polled: SutureOS has no usable USB interrupt route, so the shell idle
 *     hook and the GUI frame loops call usb_xhci_idle(), which drains the event
 *     ring and re-arms one interrupt-IN TRB per boot HID endpoint.
 *   - The class/decoding layer is shared with the EHCI driver: reports go to
 *     usb_hid_ingest_report() in kernel/drivers/usb_hid.c, which translates
 *     them into the PS/2 input path. This file only moves bytes.
 *   - Boot devices only (bInterfaceSubClass=1, protocol 1/2) are decoded. A
 *     HID interface that is not a boot interface gets its report descriptor
 *     length logged and is left alone (no HID report parser here).
 *   - Hot-plug: usb_xhci_scan() reads PORTSC (bounded port count) and enumerates
 *     a newly connected device; unplug releases the slot's bookkeeping.
 *   - Every wait is bounded and instrumented: a broken controller can never
 *     hang the boot, it reports the wait it was in.
 *   - QEMU's usb-kbd/usb-mouse sit on USB2 ports of qemu-xhci, so the SuperSpeed
 *     path is not exercised by the acceptance run (honest limitation, see
 *     scripts/usb_keyboard_acceptance.py).
 */
#ifndef STITCH_USB_XHCI_H
#define STITCH_USB_XHCI_H

#include <stitch/types.h>

#ifdef __cplusplus
extern "C" {
#endif

/* Maximum number of boot HID devices this driver keeps (keyboard + mouse + a
 * couple of spares). */
#define USB_XHCI_MAX_DEV 8

/* Bring up every xHCI controller found on PCI and claim the boot HID devices
 * behind its root ports. Idempotent and lazy (usb_xhci_poll()/scan() call it on
 * first use). Returns the number of HID devices claimed; 0 with one
 * "[usb-xhci] no controller" line on a machine that has none. */
int usb_xhci_init(void);

/* 1 when at least one boot HID device was claimed by this driver. */
int usb_xhci_present(void);

/* Number of claimed devices (index range accepted by the two accessors). */
int usb_xhci_count(void);
int usb_xhci_kind(int i);
const char *usb_xhci_name(int i);

/* Rate-limited idle hook: drains the event ring and re-arms one interrupt-IN
 * TRB per device (round robin). One global compare when no controller exists. */
void usb_xhci_idle(void);

/* Drain the event ring right now and return the number of reports handled
 * (used by `usbinfo` and by the idle hooks). */
int usb_xhci_poll(void);

/* Root-port rescan for hot-plug (bounded; cheap when nothing changed).
 * Returns the number of claimed devices afterwards. */
int usb_xhci_scan(void);

#ifdef __cplusplus
}
#endif

#endif /* STITCH_USB_XHCI_H */
