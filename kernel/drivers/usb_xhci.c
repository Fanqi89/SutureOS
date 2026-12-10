/* SutureOS module: xHCI (USB 3.x) host controller driver.
 *
 * Provenance: written for SutureOS (GPL-3.0); no third-party driver code was
 * copied. References used:
 *   - xHCI 1.1 specification: register map (CAPLENGTH/HCSPARAMS/HCCPARAMS/
 *     DBOFF/RTSOFF, operational, port, runtime and doorbell register groups),
 *     TRB formats, command ring / event ring / ERST / DCBAA layout, command
 *     completion and transfer event layouts;
 *   - Linux drivers/usb/host/xhci.h + xhci-ring.c, read only as a field-layout
 *     cross-check (TRB type in bits 15:10, IDT bit 6, DIR_IN bit 16, transfer
 *     type TRT in bits 17:16, CErr in bits 2:1, slot/endpoint context dwords,
 *     link TRB Toggle-Cycle bit 1);
 *   - the local skill "xhci-usb3-controller-bringup": every listed pitfall is
 *     handled here (inline 8-byte Setup Stage TRB with IDT, doorbell DB target
 *     in the low byte, ERDP.EHB write-1-to-clear only when read back as 1,
 *     Configure Endpoint retry without EP0, CErr shifted into bits 2:1,
 *     SuperSpeed bMaxPacketSize0 is an exponent, bounded instrumented waits).
 *
 * What this driver does
 *   1. PCI enumeration of class 0x0C / subclass 0x03 / prog-if 0x30, BAR0 MMIO
 *      identity map, bus-master enable, BIOS->OS ownership handoff.
 *   2. HCRST, command ring, event ring + ERST + interrupter, DCBAA, CONFIG,
 *      USBCMD.RS.
 *   3. Per connected root port: Enable Slot -> port reset/speed -> Address
 *      Device in two passes (BSR=1 read the 8-byte device descriptor, then
 *      BSR=0 with the real bMaxPacketSize0) -> full descriptors ->
 *      SET_CONFIGURATION -> Configure Endpoint -> SET_IDLE + SET_PROTOCOL.
 *   4. Polled boot keyboard / boot mouse interrupt-IN: one TRB in flight per
 *      endpoint, event ring drained by usb_xhci_poll(), reports handed to the
 *      shared HID decoder in usb_hid.c (which injects them into the PS/2 input
 *      path, so the shell and both GUI runners see them).
 *
 * Honest limitations
 *   - Boot-protocol devices only (HID subclass 1 / protocol 1 or 2). A HID
 *     interface that is not a boot interface gets its report descriptor length
 *     logged and is then left alone: there is no HID report parser here.
 *   - QEMU's usb-kbd / usb-mouse attach to the USB2 ports of qemu-xhci, so the
 *     SuperSpeed path is implemented but not exercised by the acceptance run.
 *   - No hubs, no streams, no isochronous, no bulk (mass storage over xHCI is
 *     not implemented), no interrupt delivery (polled only), no suspend/resume.
 *   - Every wait is bounded; a dead controller costs a few hundred ms of boot
 *     time and prints the wait it was in, never a hang.
 */
#include <stitch/types.h>
#include <stitch/string.h>
#include <stitch/console.h>
#include <stitch/io.h>

#include "mmu.h"          /* mmu_map_mmio_identity()                     */
#include "time_source.h"  /* bounded, fine-grained waits                 */
#include "usb_hid.h"      /* shared boot-report decoder + PS/2 injection */
#include "usb_xhci.h"

/* ===================== sizes / limits ===================== */
#define XHCI_MAX_SLOTS      8u     /* slots we enable (DCBAA has +1)      */
#define XHCI_DCBAA_ENTRIES  65u    /* MaxSlotsEn is clamped to 8          */
#define XHCI_CMD_TRBS       256u   /* command ring is 256 TRBs by spec    */
#define XHCI_EV_TRBS        64u
#define XHCI_XFER_TRBS      64u    /* transfer ring (one TRB in flight)   */
#define XHCI_MAX_PORTS      32u
#define XHCI_REPORT_MAX     8u
#define XHCI_CTL_BUF_BYTES  1024u
#define XHCI_DEV_CTX_BYTES  2048u  /* 64-byte contexts: slot + 31 eps     */
#define XHCI_IN_CTX_BYTES   4096u
#define XHCI_SCRATCH_MAX    8u

#define XHCI_MMIO_SPAN      0x20000u   /* cap + op + runtime + doorbells   */

/* ===================== TRB ===================== */
typedef struct {
    uint64_t param;
    uint32_t status;
    uint32_t control;
} __attribute__((aligned(16))) xhci_trb_t;

/* TRB types (xHCI 1.1 table 6-91). */
#define XHCI_TRB_NORMAL        1u
#define XHCI_TRB_SETUP         2u
#define XHCI_TRB_DATA          3u
#define XHCI_TRB_STATUS        4u
#define XHCI_TRB_LINK          6u
#define XHCI_TRB_ENABLE_SLOT   9u
#define XHCI_TRB_ADDR_DEV      11u
#define XHCI_TRB_CONFIG_EP     12u
#define XHCI_TRB_TRANSFER_EV   32u
#define XHCI_TRB_CMD_COMPLETE  33u
#define XHCI_TRB_PORT_STATUS   34u

/* TRB control-dword bits. */
#define XHCI_TRB_CYCLE   (1u << 0)
#define XHCI_TRB_TC      (1u << 1)     /* link: toggle cycle             */
#define XHCI_TRB_ISP     (1u << 2)     /* data: interrupt on short pkt   */
#define XHCI_TRB_IOC     (1u << 5)
#define XHCI_TRB_IDT     (1u << 6)     /* setup: immediate data          */
#define XHCI_TRB_BSR     (1u << 9)     /* address device: block set addr */
#define XHCI_TRB_DIR_IN  (1u << 16)
#define XHCI_TRB_TYPE(t) ((uint32_t)(t) << 10)

/* Completion codes we care about. */
#define XHCI_CC_SUCCESS      1u
#define XHCI_CC_SHORT_PACKET 13u

/* ===================== register offsets ===================== */
#define XHCI_CAP_CAPLENGTH   0x00u
#define XHCI_CAP_HCIVERSION  0x02u
#define XHCI_CAP_HCSPARAMS1  0x04u
#define XHCI_CAP_HCSPARAMS2  0x08u
#define XHCI_CAP_HCCPARAMS1  0x10u
#define XHCI_CAP_DBOFF       0x14u
#define XHCI_CAP_RTSOFF      0x18u

#define XHCI_OP_USBCMD       0x00u
#define XHCI_OP_USBSTS       0x04u
#define XHCI_OP_PAGESIZE     0x08u
#define XHCI_OP_CRCR         0x18u
#define XHCI_OP_DCBAAP       0x30u
#define XHCI_OP_CONFIG       0x38u
#define XHCI_OP_PORTS        0x400u     /* + 0x10 * (port - 1) */

#define XHCI_IR_IMAN         0x00u
#define XHCI_IR_ERSTSZ       0x08u
#define XHCI_IR_ERSTBA       0x10u
#define XHCI_IR_ERDP         0x18u
#define XHCI_IR0_OFF         0x20u      /* interrupter 0 inside runtime  */

/* USBCMD / USBSTS. */
#define XHCI_CMD_RS          (1u << 0)
#define XHCI_CMD_HCRST       (1u << 1)
#define XHCI_STS_HCH         (1u << 0)
#define XHCI_STS_CNR         (1u << 11)

/* PORTSC. */
#define XHCI_PORT_CCS        (1u << 0)
#define XHCI_PORT_PED        (1u << 1)
#define XHCI_PORT_PR         (1u << 4)
#define XHCI_PORT_PLS_MASK   (0xFu << 5)
#define XHCI_PORT_PP         (1u << 9)
#define XHCI_PORT_SPEED_MASK (0xFu << 10)
#define XHCI_PORT_SPEED_SHIFT 10
#define XHCI_PORT_CSC        (1u << 17)
#define XHCI_PORT_PEC        (1u << 18)
#define XHCI_PORT_WRC        (1u << 19)
#define XHCI_PORT_OCC        (1u << 20)
#define XHCI_PORT_PRC        (1u << 21)
#define XHCI_PORT_PLC        (1u << 22)
#define XHCI_PORT_CEC        (1u << 23)
#define XHCI_PORT_CHANGE     (XHCI_PORT_CSC | XHCI_PORT_PEC | XHCI_PORT_WRC | \
                              XHCI_PORT_OCC | XHCI_PORT_PRC | XHCI_PORT_PLC | \
                              XHCI_PORT_CEC)

/* Port speeds (xHCI 1.1 table 5-27). */
#define XHCI_SPEED_FULL    1u
#define XHCI_SPEED_LOW     2u
#define XHCI_SPEED_HIGH    3u
#define XHCI_SPEED_SUPER   4u

/* ===================== context field bits ===================== */
#define XHCI_LAST_CTX(p)      ((uint32_t)(p) << 27)
#define XHCI_ROUTE_STRING(p)  ((uint32_t)(p) & 0xFFFFFu)
#define XHCI_DEV_SPEED(p)     (((uint32_t)(p) & 0xFu) << 20)
#define XHCI_ROOT_HUB_PORT(p) (((uint32_t)(p) & 0xFFu) << 16)

#define XHCI_EP_TYPE_CTRL     4u
#define XHCI_EP_TYPE_INT_IN   7u
#define XHCI_EP_TYPE(p)       ((uint32_t)(p) << 3)
#define XHCI_CERR(p)          (((uint32_t)(p) & 0x3u) << 1)
#define XHCI_MAX_PACKET(p)    (((uint32_t)(p) & 0xFFFFu) << 16)
#define XHCI_EP_INTERVAL(p)   (((uint32_t)(p) & 0xFFu) << 16)
#define XHCI_EP_AVG_LEN(p)    ((uint32_t)(p) & 0xFFFFu)

/* USB descriptor / request constants (USB 2.0 ch.9). */
#define USB_DESC_DEVICE      0x01u
#define USB_DESC_CONFIG      0x02u
#define USB_DESC_INTERFACE   0x04u
#define USB_DESC_ENDPOINT    0x05u
#define USB_DESC_HID         0x21u
#define USB_DESC_HID_REPORT  0x22u
#define USB_CLASS_HID        0x03u
#define HID_SUBCLASS_BOOT    0x01u
#define HID_PROTO_KEYBOARD   0x01u
#define HID_PROTO_MOUSE      0x02u
#define HID_REQ_SET_IDLE     0x0Au
#define HID_REQ_SET_PROTOCOL 0x0Bu
#define USB_REQ_SET_CONFIG   9u

/* ===================== PCI (mechanism #1) ===================== */
#define XHCI_PCI_ADDR 0xCF8u
#define XHCI_PCI_DATA 0xCFCu
#define XHCI_PCI_CMD  0x04u
#define XHCI_PCI_BAR0 0x10u
#define XHCI_PCI_CMD_MEM (1u << 1)
#define XHCI_PCI_CMD_BM  (1u << 2)

static uint32_t xhci_pci_read32(uint8_t bus, uint8_t dev, uint8_t fn, uint8_t off)
{
    const uint32_t addr = 0x80000000u | ((uint32_t)bus << 16) |
                          ((uint32_t)dev << 11) | ((uint32_t)fn << 8) |
                          (uint32_t)(off & 0xFCu);

    outl(XHCI_PCI_ADDR, addr);
    return inl(XHCI_PCI_DATA);
}

static void xhci_pci_write32(uint8_t bus, uint8_t dev, uint8_t fn, uint8_t off,
                             uint32_t v)
{
    const uint32_t addr = 0x80000000u | ((uint32_t)bus << 16) |
                          ((uint32_t)dev << 11) | ((uint32_t)fn << 8) |
                          (uint32_t)(off & 0xFCu);

    outl(XHCI_PCI_ADDR, addr);
    outl(XHCI_PCI_DATA, v);
}

/* ===================== MMIO access ===================== */
static volatile uint8_t *g_mmio;
static uint32_t g_op;             /* operational register group offset */
static uint32_t g_rt;             /* runtime register group offset     */
static uint32_t g_db;             /* doorbell array offset             */
static uint32_t g_max_slots;
static uint32_t g_max_ports;
static uint32_t g_ctx_size = 32u;
static int      g_ready;          /* controller running                */
static int      g_inited;
static int      g_no_controller;
static uint32_t g_idle_calls;
static uint32_t g_rr;             /* round-robin poll cursor           */
static uint32_t g_port_ccs[XHCI_MAX_PORTS + 1u];
static int      g_port_ev;        /* a port status change was seen     */

static uint32_t xhci_read32(uint32_t off)
{
    return *(volatile uint32_t *)(g_mmio + off);
}

static void xhci_write32(uint32_t off, uint32_t v)
{
    *(volatile uint32_t *)(g_mmio + off) = v;
}

static uint64_t xhci_read64(uint32_t off)
{
    const uint32_t lo = xhci_read32(off);
    const uint32_t hi = xhci_read32(off + 4u);

    return ((uint64_t)hi << 32) | (uint64_t)lo;
}

static void xhci_write64(uint32_t off, uint64_t v)
{
    /* Low dword first, like Linux's lo_hi_writeq(). */
    xhci_write32(off, (uint32_t)(v & 0xFFFFFFFFu));
    xhci_write32(off + 4u, (uint32_t)(v >> 32));
}

/* ===================== bounded waits / delays ===================== */
#define XHCI_SPIN_BACKSTOP 40000000u   /* absolute "never hang" backstop */

static uint64_t xhci_now_ns(void)
{
    return time_source_now_ns();
}

static void xhci_delay_us(uint32_t us)
{
    const time_source_t *src = time_source_best();
    uint64_t need;
    uint64_t start;
    uint32_t spins = 0;

    if (src == NULL || src->read == NULL || src->freq_hz < 1000000ull) {
        /* No fine-grained source yet: bounded pause spin, never a hang. */
        for (spins = 0; spins < us * 100u && spins < 20000000u; spins++)
            __asm__ volatile("pause");
        return;
    }
    need = src->freq_hz * (uint64_t)us / 1000000ull;
    if (need == 0ull)
        need = 1ull;
    start = src->read();
    while ((src->read() - start) < need)
        __asm__ volatile("pause");
}

static void xhci_delay_ms(uint32_t ms)
{
    while (ms-- > 0u)
        xhci_delay_us(1000u);
}

static int xhci_expired(uint64_t deadline, uint32_t *spins)
{
    if (++(*spins) > XHCI_SPIN_BACKSTOP)
        return 1;
    return xhci_now_ns() >= deadline;
}

/* ===================== DMA memory ===================== */
/* Everything is a page-aligned/64-byte-aligned .bss arena: the kernel maps
 * .bss identity, so the physical address of a buffer is its virtual address
 * (the same trick usb_ehci.c uses). */

static xhci_trb_t g_cmd_ring_mem[XHCI_CMD_TRBS] __attribute__((aligned(64)));
static xhci_trb_t g_ev_ring_mem[XHCI_EV_TRBS] __attribute__((aligned(64)));
static uint64_t   g_erst[2] __attribute__((aligned(64)));
static uint64_t   g_dcbaa[XHCI_DCBAA_ENTRIES] __attribute__((aligned(64)));
static uint8_t    g_dev_ctx[XHCI_MAX_SLOTS + 1u][XHCI_DEV_CTX_BYTES]
                          __attribute__((aligned(64)));
static uint8_t    g_in_ctx[XHCI_IN_CTX_BYTES] __attribute__((aligned(64)));
static xhci_trb_t g_ep0_ring_mem[XHCI_MAX_SLOTS + 1u][XHCI_XFER_TRBS]
                          __attribute__((aligned(64)));
static xhci_trb_t g_intr_ring_mem[XHCI_MAX_SLOTS + 1u][XHCI_XFER_TRBS]
                          __attribute__((aligned(64)));
static uint8_t    g_ctl_buf[XHCI_CTL_BUF_BYTES] __attribute__((aligned(64)));
static uint64_t   g_scratch_arr[XHCI_SCRATCH_MAX] __attribute__((aligned(64)));
static uint8_t    g_scratch_pages[XHCI_SCRATCH_MAX][4096]
                          __attribute__((aligned(4096)));

/* ===================== rings ===================== */
struct xhci_ring {
    xhci_trb_t *trb;
    uint32_t    size;
    uint32_t    idx;
    uint32_t    cycle;
    uint64_t    phys;
};

static struct xhci_ring g_cmd_ring;
static struct xhci_ring g_ep0_ring[XHCI_MAX_SLOTS + 1u];
static struct xhci_ring g_intr_ring[XHCI_MAX_SLOTS + 1u];

static void xhci_ring_init(struct xhci_ring *r, xhci_trb_t *mem, uint32_t size)
{
    xhci_trb_t *link;

    memset(mem, 0, (uint64_t)size * sizeof(xhci_trb_t));
    r->trb = mem;
    r->size = size;
    r->idx = 0;
    r->cycle = 1u;
    r->phys = (uint64_t)(uintptr_t)mem;

    /* Materialise the link TRB up front: the controller may fetch it as soon
     * as an endpoint dequeue pointer points at the last entry. */
    link = &mem[size - 1u];
    link->param = r->phys;
    link->status = 0;
    link->control = XHCI_TRB_TYPE(XHCI_TRB_LINK) | XHCI_TRB_TC | 1u;
}

/* Next TRB slot to write; consuming a wrap rewrites the link TRB and toggles
 * the producer cycle state, exactly like the consumers expect. */
static xhci_trb_t *xhci_ring_next(struct xhci_ring *r)
{
    if (r->idx == r->size - 1u) {
        xhci_trb_t *link = &r->trb[r->size - 1u];

        link->param = r->phys;
        link->status = 0;
        link->control = XHCI_TRB_TYPE(XHCI_TRB_LINK) | XHCI_TRB_TC |
                        (r->cycle & 1u);
        r->idx = 0;
        r->cycle ^= 1u;
    }
    return &r->trb[r->idx];
}

/* Dequeue pointer for a context: the next ring position + the DCS (cycle)
 * bit. May consume a wrap so the value is always "the next TRB". */
static uint64_t xhci_ring_deq(struct xhci_ring *r)
{
    xhci_trb_t *t = xhci_ring_next(r);

    return (uint64_t)(uintptr_t)t | (uint64_t)(r->cycle & 1u);
}

static void xhci_doorbell(uint32_t slot, uint32_t target)
{
    /* Pitfall: the DB Target is the LOW BYTE of the doorbell dword. Writing
     * `1 | (dci << 8)` silently works for EP0 and breaks every data endpoint. */
    xhci_write32(g_db + slot * 4u, target & 0xFFu);
}

/* ===================== event ring ===================== */
static uint32_t g_ev_idx;
static uint32_t g_ev_cycle = 1u;

/* The control transfer currently waiting (up to 3 TRB addresses: setup, data,
 * status). The status-stage event is the one that proves the transfer. */
static uint64_t g_ctl_addr[3];
static int      g_ctl_n;
static int      g_ctl_done;
static int      g_ctl_cc;
static uint32_t g_ctl_residue;

/* Command completion of the command currently in flight. */
static int      g_cmd_done;
static uint64_t g_cmd_addr;
static int      g_cmd_cc;
static int      g_cmd_slot;

struct xhci_dev;

static void xhci_hid_complete(struct xhci_dev *d, int cc, uint32_t residue);
static struct xhci_dev *xhci_dev_by_armed(uint64_t addr);

static void xhci_event_poll(void)
{
    uint32_t guard = 0;

    if (!g_ready)
        return;

    while (guard++ < (XHCI_EV_TRBS * 2u)) {
        xhci_trb_t *e = &g_ev_ring_mem[g_ev_idx];
        const uint32_t type = (e->control >> 10) & 0x3Fu;

        if ((e->control & XHCI_TRB_CYCLE) != g_ev_cycle)
            break;                              /* empty slot */

        if (type == XHCI_TRB_CMD_COMPLETE) {
            /* status dword: completion code 31:24, slot id 7:0. */
            g_cmd_cc = (int)((e->status >> 24) & 0xFFu);
            g_cmd_slot = (int)((e->control >> 24) & 0xFFu);
            g_cmd_addr = e->param;
            g_cmd_done = 1;
        } else if (type == XHCI_TRB_TRANSFER_EV) {
            const int cc = (int)((e->status >> 24) & 0xFFu);
            const uint32_t residue = e->status & 0x00FFFFFFu;
            const uint64_t addr = e->param;
            int i;

            if (g_ctl_n > 0) {
                for (i = 0; i < g_ctl_n; i++) {
                    if (g_ctl_addr[i] == addr) {
                        /* The status stage (last TRB) is the authoritative
                         * completion; a short data stage only updates the
                         * residue and keeps us waiting for the status event. */
                        if (i == g_ctl_n - 1 || (cc != (int)XHCI_CC_SUCCESS &&
                                                 cc != (int)XHCI_CC_SHORT_PACKET)) {
                            g_ctl_done = 1;
                            g_ctl_cc = cc;
                            g_ctl_residue = residue;
                        }
                        break;
                    }
                }
                if (i != g_ctl_n) {
                    /* consumed by the control wait */
                } else {
                    struct xhci_dev *d = xhci_dev_by_armed(addr);

                    if (d != NULL)
                        xhci_hid_complete(d, cc, residue);
                }
            } else {
                struct xhci_dev *d = xhci_dev_by_armed(addr);

                if (d != NULL)
                    xhci_hid_complete(d, cc, residue);
            }
        } else if (type == XHCI_TRB_PORT_STATUS) {
            g_port_ev = 1;
        }

        g_ev_idx++;
        if (g_ev_idx >= XHCI_EV_TRBS) {
            g_ev_idx = 0;
            g_ev_cycle ^= 1u;
        }
    }

    /* ERDP: point at the next unconsumed TRB and clear EHB only when the
     * hardware actually raised it (write-1-to-clear; a blind write loses
     * events on some controllers). */
    {
        uint64_t ptr = (uint64_t)(uintptr_t)&g_ev_ring_mem[g_ev_idx];
        const uint32_t erdp_off = g_rt + XHCI_IR0_OFF + XHCI_IR_ERDP;
        const uint64_t cur = xhci_read64(erdp_off);

        if ((cur & 0x8ull) != 0ull)
            ptr |= 0x8ull;
        xhci_write64(erdp_off, ptr);
        /* Clear a pending interrupt latch we never enabled anyway. */
        xhci_write32(g_rt + XHCI_IR0_OFF + XHCI_IR_IMAN,
                     xhci_read32(g_rt + XHCI_IR0_OFF + XHCI_IR_IMAN) | 1u);
    }
}

/* ===================== devices ===================== */
struct xhci_dev {
    int        used;
    int        index;
    int        kind;             /* USB_HID_KIND_*                     */
    int        speed;
    uint8_t    slot;
    uint8_t    port;
    uint8_t    iface;
    uint8_t    ep;
    uint8_t    dci;              /* 2*ep + 1 for an IN endpoint        */
    uint16_t   mps;
    uint8_t    interval;
    uint8_t    report_len;
    uint64_t   armed;            /* TRB address of the in-flight transfer */
    uint8_t    report[64];
    uint8_t    last[USB_HID_REPORT_MAX];
    uint8_t    last_buttons;
    uint32_t   kicks;
    uint32_t   reports;
    uint32_t   errors;
    uint32_t   slot_ctx[4];      /* input slot context for Configure EP */
    char       name[40];
};

static struct xhci_dev g_dev[USB_XHCI_MAX_DEV];

static struct xhci_dev *xhci_dev_by_armed(uint64_t addr)

{
    int i;

    if (addr == 0ull)
        return NULL;
    for (i = 0; i < (int)USB_XHCI_MAX_DEV; i++) {
        if (g_dev[i].used && g_dev[i].armed == addr)
            return &g_dev[i];
    }
    return NULL;
}

static void xhci_hid_complete(struct xhci_dev *d, int cc, uint32_t residue)
{
    const uint32_t len = d->report_len;

    d->armed = 0;
    if (cc == (int)XHCI_CC_SUCCESS || cc == (int)XHCI_CC_SHORT_PACKET) {
        const uint32_t got = (residue < len) ? (len - residue) : 0u;

        d->reports++;
        if (got > 0u) {
            (void)usb_hid_ingest_report(USB_HID_SRC_XHCI, d->kind, d->index,
                                        d->report, got, d->last,
                                        &d->last_buttons);
        }
        return;
    }
    /* A halted/error endpoint: count it, complain a few times, and keep the
     * device around (a stale TRB is re-armed only after the endpoint is
     * configured again, which this driver does not do). */
    d->errors++;
    if (d->errors <= 3u) {
        console_printf("[usb-xhci] transfer error cc=%d slot=%d ep=%u "
                       "(reports=%u errors=%u)\n",
                       (int64_t)cc, (uint64_t)d->slot, (uint64_t)d->dci,
                       (uint64_t)d->reports, (uint64_t)d->errors);
    }
}

static void xhci_arm_intr(struct xhci_dev *d)
{
    struct xhci_ring *r = &g_intr_ring[d->slot];
    xhci_trb_t *t = xhci_ring_next(r);
    const uint64_t addr = (uint64_t)(uintptr_t)t;

    t->param = (uint64_t)(uintptr_t)d->report;
    t->status = (uint32_t)d->report_len;          /* TRB_LEN in bits 16:0 */
    t->control = XHCI_TRB_TYPE(XHCI_TRB_NORMAL) | XHCI_TRB_IOC |
                 (r->cycle & 1u);
    d->armed = addr;
    r->idx++;
    d->kicks++;
    __asm__ volatile("mfence" ::: "memory");
    xhci_doorbell(d->slot, d->dci);
}

/* ===================== commands ===================== */
static int xhci_command(uint32_t type, uint64_t param, uint32_t status,
                        uint32_t flags, int slot, int *out_slot)
{
    xhci_trb_t *t;
    uint64_t addr;
    uint64_t deadline;
    uint32_t spins = 0;

    if (!g_ready)
        return -1;

    t = xhci_ring_next(&g_cmd_ring);
    t->param = param;
    t->status = status;
    t->control = XHCI_TRB_TYPE(type) |
                 (((uint32_t)slot & 0xFFu) << 24) |
                 flags | (g_cmd_ring.cycle & 1u);
    addr = (uint64_t)(uintptr_t)t;
    g_cmd_ring.idx++;

    g_cmd_done = 0;
    g_cmd_addr = addr;
    __asm__ volatile("mfence" ::: "memory");
    xhci_doorbell(0, 0);

    deadline = xhci_now_ns() + 250000000ull;      /* 250 ms */
    while (!g_cmd_done) {
        xhci_event_poll();
        if (g_cmd_done)
            break;
        if (xhci_expired(deadline, &spins)) {
            console_printf("[usb-xhci] cmd TIMEOUT type=%u slot=%d want=%x\n",
                           (uint64_t)type, (int64_t)slot, addr);
            return -2;
        }
        xhci_delay_us(50u);
    }
    if (out_slot != NULL)
        *out_slot = g_cmd_slot;
    return g_cmd_cc;
}

/* ===================== control transfers (EP0) ===================== */
static int xhci_control(int slot, uint16_t mps, const uint8_t setup[8],
                        void *buf, uint32_t len, int in)
{
    struct xhci_ring *r;
    xhci_trb_t *t;
    uint64_t status_addr;
    uint64_t deadline;
    uint32_t spins = 0;
    uint64_t p;
    uint32_t dir_bits;

    (void)mps;
    if (slot <= 0 || slot > (int)XHCI_MAX_SLOTS)
        return -1;
    r = &g_ep0_ring[slot];

    g_ctl_done = 0;
    g_ctl_cc = 0;
    g_ctl_residue = 0;
    g_ctl_n = 0;

    /* Setup Stage: the 8-byte packet is INLINE in the TRB (IDT=1). Writing a
     * buffer address with IDT=0 makes the controller read the field as a
     * pointer, raise nothing and hang the transfer forever. */
    t = xhci_ring_next(r);
    memcpy(&p, setup, 8u);
    t->param = p;
    t->status = 8u;                       /* TRB transfer length = 8 bytes */
    dir_bits = (len == 0u) ? 0u : (in ? 3u : 2u);   /* TRT in bits 17:16 */
    t->control = XHCI_TRB_TYPE(XHCI_TRB_SETUP) | XHCI_TRB_IDT |
                 (dir_bits << 16) | (r->cycle & 1u);
    g_ctl_addr[g_ctl_n++] = (uint64_t)(uintptr_t)t;
    r->idx++;

    if (len > 0u) {
        t = xhci_ring_next(r);
        t->param = (uint64_t)(uintptr_t)buf;
        t->status = len & 0xFFFFFFu;
        t->control = XHCI_TRB_TYPE(XHCI_TRB_DATA) |
                     (in ? (XHCI_TRB_DIR_IN | XHCI_TRB_ISP) : 0u) |
                     (r->cycle & 1u);
        g_ctl_addr[g_ctl_n++] = (uint64_t)(uintptr_t)t;
        r->idx++;
    }

    /* Status Stage: OUT when the device just sent data (IN), IN otherwise.
     * IOC lives here only - the data stage must not raise the completion
     * event, the residue reported by this stage is the actual length. */
    t = xhci_ring_next(r);
    t->param = 0;
    t->status = 0;
    t->control = XHCI_TRB_TYPE(XHCI_TRB_STATUS) | XHCI_TRB_IOC |
                 (((len > 0u) && in) ? 0u : XHCI_TRB_DIR_IN) |
                 (r->cycle & 1u);
    status_addr = (uint64_t)(uintptr_t)t;
    g_ctl_addr[g_ctl_n++] = status_addr;
    r->idx++;

    __asm__ volatile("mfence" ::: "memory");
    xhci_doorbell((uint32_t)slot, 1u);            /* DCI 1 = EP0 */

    deadline = xhci_now_ns() + 750000000ull;      /* 750 ms */
    while (!g_ctl_done) {
        xhci_event_poll();
        if (g_ctl_done)
            break;
        if (xhci_expired(deadline, &spins)) {
            console_printf("[usb-xhci] ctl TIMEOUT slot=%d len=%u in=%d "
                           "want/seen=%x/%x cc=%d\n",
                           (int64_t)slot, (uint64_t)len, (int64_t)in,
                           status_addr, (uint64_t)g_ev_idx,
                           (int64_t)g_ctl_cc);
            return -2;
        }
        xhci_delay_us(50u);
    }

    g_ctl_n = 0;
    if (g_ctl_cc != (int)XHCI_CC_SUCCESS &&
        g_ctl_cc != (int)XHCI_CC_SHORT_PACKET) {
        return -3;
    }
    if (len > 0u && g_ctl_residue > len)
        return -4;
    return (int)(len - g_ctl_residue);
}

/* Build the descriptors' request bytes. */
static void xhci_get_desc_setup(uint8_t out[8], uint8_t recipient, uint8_t type,
                                uint8_t index, uint16_t len)
{
    out[0] = (uint8_t)(0x80u | (recipient & 0x1Fu));
    out[1] = 6u;
    out[2] = 0;
    out[3] = type;
    out[4] = index;
    out[5] = 0;
    out[6] = (uint8_t)(len & 0xFFu);
    out[7] = (uint8_t)((len >> 8) & 0xFFu);
}

static void xhci_class_setup(uint8_t out[8], uint8_t req, uint16_t value,
                             uint16_t index)
{
    out[0] = 0x21u;                               /* host->device, class, iface */
    out[1] = req;
    out[2] = (uint8_t)(value & 0xFFu);
    out[3] = (uint8_t)((value >> 8) & 0xFFu);
    out[4] = (uint8_t)(index & 0xFFu);
    out[5] = (uint8_t)((index >> 8) & 0xFFu);
    out[6] = 0;
    out[7] = 0;
}

/* ===================== input context builders ===================== */
static uint8_t *xhci_in_slot(void)
{
    return g_in_ctx + g_ctx_size;
}

static uint8_t *xhci_in_ep(uint32_t dci)
{
    return g_in_ctx + g_ctx_size * (1u + dci);
}

static uint32_t *xhci_ctx_dw(uint8_t *ctx, uint32_t dw)
{
    return (uint32_t *)(void *)(ctx + dw * 4u);
}

/* Slot context as the controller expects it for Address Device / Configure
 * Endpoint (32-byte or 64-byte context, first four dwords identical). */
static void xhci_slot_ctx_fill(uint8_t speed, uint8_t port, uint8_t last_dci)
{
    uint32_t *sc = xhci_ctx_dw(xhci_in_slot(), 0);

    memset(xhci_in_slot(), 0, g_ctx_size);
    sc[0] = XHCI_ROUTE_STRING(0u) | XHCI_DEV_SPEED(speed) |
            XHCI_LAST_CTX(last_dci);
    sc[1] = XHCI_ROOT_HUB_PORT(port);
    sc[2] = 0;
    sc[3] = 0;
}

static void xhci_ep0_ctx_fill(uint16_t mps, uint64_t deq)
{
    uint8_t *ep = xhci_in_ep(1u);
    uint32_t *dw = xhci_ctx_dw(ep, 0);

    memset(ep, 0, g_ctx_size);
    dw[0] = 0;                                     /* state disabled      */
    dw[1] = XHCI_MAX_PACKET(mps) | XHCI_CERR(3u) | XHCI_EP_TYPE(XHCI_EP_TYPE_CTRL);
    dw[2] = (uint32_t)(deq & 0xFFFFFFFFu);
    dw[3] = (uint32_t)(deq >> 32);
    dw[4] = XHCI_EP_AVG_LEN(8u);
}

static void xhci_icc_flags(uint32_t add_flags, uint32_t drop_flags)
{
    uint32_t *icc = xhci_ctx_dw(g_in_ctx, 0);

    icc[0] = drop_flags;
    icc[1] = add_flags;
    icc[2] = 0;
    icc[3] = 0;
    icc[4] = 0;
    icc[5] = 0;
    icc[6] = 0;
    icc[7] = 0;
}

/* ===================== port handling ===================== */
static uint32_t xhci_portsc(uint32_t port)
{
    return xhci_read32(g_op + XHCI_OP_PORTS + (port - 1u) * 0x10u);
}

static void xhci_portsc_write(uint32_t port, uint32_t v)
{
    xhci_write32(g_op + XHCI_OP_PORTS + (port - 1u) * 0x10u, v);
}

static const char *xhci_speed_name(int speed)
{
    switch (speed) {
    case XHCI_SPEED_FULL:  return "full";
    case XHCI_SPEED_LOW:   return "low";
    case XHCI_SPEED_HIGH:  return "high";
    case XHCI_SPEED_SUPER: return "super";
    default:               return "unknown";
    }
}

static uint16_t xhci_default_mps(int speed)
{
    switch (speed) {
    case XHCI_SPEED_HIGH:  return 64u;
    case XHCI_SPEED_SUPER: return 512u;
    case XHCI_SPEED_FULL:
    case XHCI_SPEED_LOW:
    default:               return 8u;
    }
}

/* Reset one root port. Returns 0 when the port came back enabled. */
static int xhci_reset_port(uint32_t port, int *out_speed)
{
    uint32_t sc = xhci_portsc(port);
    uint64_t deadline;
    uint32_t spins = 0;
    int speed;

    if (!(sc & XHCI_PORT_CCS))
        return -1;

    /* Power is already on in QEMU; keep the PP bit so the write cannot power
     * the port down. Only PR is set (a W1S bit). */
    xhci_portsc_write(port, (sc & XHCI_PORT_PP) | XHCI_PORT_PR);

    deadline = xhci_now_ns() + 200000000ull;      /* 200 ms */
    for (;;) {
        sc = xhci_portsc(port);
        if (sc & XHCI_PORT_PRC)
            break;                                 /* reset completed */
        if (xhci_expired(deadline, &spins)) {
            console_printf("[usb-xhci] port %u reset TIMEOUT portsc=%x\n",
                           (uint64_t)port, sc, 0);
            return -1;
        }
        xhci_delay_us(200u);
    }

    /* Clear every change bit (W1C) and keep PP. */
    xhci_portsc_write(port, (sc & XHCI_PORT_PP) | XHCI_PORT_CHANGE);
    sc = xhci_portsc(port);

    speed = (int)((sc & XHCI_PORT_SPEED_MASK) >> XHCI_PORT_SPEED_SHIFT);
    if (out_speed != NULL)
        *out_speed = speed;

    /* QEMU does not model the 10 ms reset delay; sampling PORTSC again after a
     * short settle keeps the PED check honest on real controllers. */
    xhci_delay_ms(10u);
    sc = xhci_portsc(port);

    if (!(sc & XHCI_PORT_PED)) {
        console_printf("[usb-xhci] port %u reset: no PED after reset "
                       "portsc=%x speed=%d\n",
                       (uint64_t)port, sc, (int64_t)speed);
        return -1;
    }
    return 0;
}

/* ===================== descriptor parsing ===================== */
struct xhci_hid_cand {
    int      valid;
    int      boot;
    uint8_t  iface;
    uint8_t  sub;
    uint8_t  proto;
    uint8_t  ep;
    uint16_t mps;
    uint8_t  interval;
    uint16_t report_len;
};

static int xhci_parse_config(const uint8_t *p, uint32_t total,
                             uint8_t *cfg_value, struct xhci_hid_cand *out)
{
    const uint8_t *end = p + total;
    struct xhci_hid_cand cur;
    struct xhci_hid_cand best_boot;
    struct xhci_hid_cand best_any;

    memset(&cur, 0, sizeof(cur));
    memset(&best_boot, 0, sizeof(best_boot));
    memset(&best_any, 0, sizeof(best_any));

    while (p + 2 <= end && p[0] >= 2u && p + p[0] <= end) {
        const uint8_t blen = p[0];
        const uint8_t btype = p[1];

        if (btype == USB_DESC_CONFIG && blen >= 9u) {
            *cfg_value = p[5];
        } else if (btype == USB_DESC_INTERFACE && blen >= 9u) {
            if (cur.valid) {
                if (cur.boot && !best_boot.valid)
                    best_boot = cur;
                if (!best_any.valid)
                    best_any = cur;
            }
            memset(&cur, 0, sizeof(cur));
            cur.iface = p[2];
            cur.sub = p[6];
            cur.proto = p[7];
            if (p[5] == USB_CLASS_HID) {
                cur.valid = 1;
                cur.boot = (cur.sub == HID_SUBCLASS_BOOT &&
                            (cur.proto == HID_PROTO_KEYBOARD ||
                             cur.proto == HID_PROTO_MOUSE)) ? 1 : 0;
            }
        } else if (btype == USB_DESC_HID && blen >= 9u && cur.valid) {
            cur.report_len = (uint16_t)p[7] | ((uint16_t)p[8] << 8);
        } else if (btype == USB_DESC_ENDPOINT && blen >= 7u && cur.valid) {
            if ((p[2] & 0x80u) && ((p[3] & 0x03u) == 0x03u) && !cur.ep) {
                cur.ep = (uint8_t)(p[2] & 0x0Fu);
                cur.mps = (uint16_t)p[4] | ((uint16_t)p[5] << 8);
                cur.interval = p[6];
            }
        }
        p += blen;
    }
    if (cur.valid) {
        if (cur.boot && !best_boot.valid)
            best_boot = cur;
        if (!best_any.valid)
            best_any = cur;
    }

    if (best_boot.valid) {
        *out = best_boot;
        return 0;
    }
    if (best_any.valid) {
        *out = best_any;
        return 0;
    }
    return -1;
}

/* ===================== enumeration ===================== */
static int xhci_set_config(int slot, uint16_t mps, uint8_t value)
{
    uint8_t setup[8];

    memset(setup, 0, sizeof(setup));
    setup[0] = 0x00u;
    setup[1] = USB_REQ_SET_CONFIG;
    setup[2] = value;
    return xhci_control(slot, mps, setup, NULL, 0u, 0) >= 0 ? 0 : -1;
}

static int xhci_configure_ep(int slot, uint8_t dci, int with_ep0,
                             const uint32_t slot_ctx[4], uint8_t speed,
                             uint8_t port, uint16_t mps, uint64_t deq,
                             uint8_t interval)
{
    uint32_t add = 1u /* slot */ | (1u << dci);
    int cc;

    if (with_ep0)
        add |= 2u;                     /* EP0 = bit 1 = DCI 1 */
    else
        add &= ~2u;

    memset(g_in_ctx, 0, sizeof(g_in_ctx));
    xhci_icc_flags(add, 0);
    if (with_ep0)
        xhci_ep0_ctx_fill(mps, xhci_ring_deq(&g_ep0_ring[slot]));
    else
        memset(xhci_in_ep(1u), 0, g_ctx_size);

    xhci_slot_ctx_fill(speed, port, dci);
    {
        uint32_t *sc = xhci_ctx_dw(xhci_in_slot(), 0);

        if (slot_ctx != NULL) {
            sc[0] = slot_ctx[0];
            sc[1] = slot_ctx[1];
            sc[2] = slot_ctx[2];
            sc[3] = 0;
            sc[0] = (sc[0] & ~(0x1Fu << 27)) | XHCI_LAST_CTX(dci);
        }
    }

    {
        uint8_t *ep = xhci_in_ep(dci);
        uint32_t *dw = xhci_ctx_dw(ep, 0);

        memset(ep, 0, g_ctx_size);
        dw[0] = XHCI_EP_INTERVAL(interval ? interval : 1u);
        dw[1] = XHCI_MAX_PACKET(mps) | XHCI_CERR(3u) |
                XHCI_EP_TYPE(XHCI_EP_TYPE_INT_IN);
        dw[2] = (uint32_t)(deq & 0xFFFFFFFFu);
        dw[3] = (uint32_t)(deq >> 32);
        dw[4] = XHCI_EP_AVG_LEN(mps);
    }

    cc = xhci_command(XHCI_TRB_CONFIG_EP,
                      (uint64_t)(uintptr_t)g_in_ctx, 0, 0, slot, NULL);
    if (cc != (int)XHCI_CC_SUCCESS && with_ep0) {
        const int first_cc = cc;
        /* QEMU 11.1 accepts only the "BIOS form": EP0 not in the add list.
         * Retry once, bounded, and say so. */
        memset(g_in_ctx, 0, sizeof(g_in_ctx));
        xhci_icc_flags(1u | (1u << dci), 0);
        memset(xhci_in_ep(1u), 0, g_ctx_size);
        xhci_slot_ctx_fill(speed, port, dci);
        {
            uint32_t *sc = xhci_ctx_dw(xhci_in_slot(), 0);

            if (slot_ctx != NULL) {
                sc[0] = slot_ctx[0];
                sc[1] = slot_ctx[1];
                sc[2] = slot_ctx[2];
                sc[3] = 0;
                sc[0] = (sc[0] & ~(0x1Fu << 27)) | XHCI_LAST_CTX(dci);
            }
        }
        {
            uint8_t *ep = xhci_in_ep(dci);
            uint32_t *dw = xhci_ctx_dw(ep, 0);

            memset(ep, 0, g_ctx_size);
            dw[0] = XHCI_EP_INTERVAL(interval ? interval : 1u);
            dw[1] = XHCI_MAX_PACKET(mps) | XHCI_CERR(3u) |
                    XHCI_EP_TYPE(XHCI_EP_TYPE_INT_IN);
            dw[2] = (uint32_t)(deq & 0xFFFFFFFFu);
            dw[3] = (uint32_t)(deq >> 32);
            dw[4] = XHCI_EP_AVG_LEN(mps);
        }
        cc = xhci_command(XHCI_TRB_CONFIG_EP,
                          (uint64_t)(uintptr_t)g_in_ctx, 0, 0, slot, NULL);
        console_printf("[usb-xhci] config ep retry without EP0: first cc=%d "
                       "second cc=%d\n", (int64_t)first_cc, (int64_t)cc, 0);
    }
    return cc;
}

static int xhci_dev_free_slot(void)
{
    int i;

    for (i = 0; i < (int)USB_XHCI_MAX_DEV; i++) {
        if (!g_dev[i].used)
            return i;
    }
    return -1;
}

static int xhci_enumerate(uint32_t port, int announce)
{
    uint8_t dev8[18];
    uint8_t cfg9[9];
    uint8_t setup[8];
    uint8_t cfg_value = 1;
    struct xhci_hid_cand cand;
    uint32_t psc;
    uint32_t total;
    int speed = 0;
    int slot = 0;
    int cc;
    int rc;
    uint16_t mps;
    uint16_t mps_real;
    uint32_t slot_ctx[4];
    uint32_t vid = 0;
    uint32_t pid = 0;
    int idx;

    psc = xhci_portsc(port);
    if (!(psc & XHCI_PORT_CCS))
        return -1;
    speed = (int)((psc & XHCI_PORT_SPEED_MASK) >> XHCI_PORT_SPEED_SHIFT);

    /* 1) Enable Slot. */
    cc = xhci_command(XHCI_TRB_ENABLE_SLOT, 0, 0, 0, 0, &slot);
    console_printf("[usb-xhci] cmd enable-slot port=%u m=%d cc=%d slot=%d\n",
                   (uint64_t)port, 0, (int64_t)cc, (int64_t)slot);
    if (cc != (int)XHCI_CC_SUCCESS || slot <= 0 ||
        slot > (int)XHCI_MAX_SLOTS)
        return -1;
    g_dcbaa[slot] = (uint64_t)(uintptr_t)g_dev_ctx[slot];

    /* 2) Port reset + speed negotiation. */
    if (xhci_reset_port(port, &speed) != 0) {
        console_printf("[usb-xhci] port %u reset failed (speed=%d)\n",
                       (uint64_t)port, (int64_t)speed, 0);
        return -1;
    }
    console_printf("[usb-xhci] port %u connected speed=%s reset ok ped=1\n",
                   (uint64_t)port, (uint64_t)(uintptr_t)xhci_speed_name(speed), 0);

    /* 3) Address Device pass 1 (BSR=1): default MPS for the port speed, so the
     *    8-byte device descriptor can be read at USB address 0. */
    xhci_ring_init(&g_ep0_ring[slot], g_ep0_ring_mem[slot], XHCI_XFER_TRBS);
    mps = xhci_default_mps(speed);
    memset(g_in_ctx, 0, sizeof(g_in_ctx));
    xhci_icc_flags(1u | 2u, 0);
    xhci_slot_ctx_fill((uint8_t)speed, (uint8_t)port, 1u);
    xhci_ep0_ctx_fill(mps, xhci_ring_deq(&g_ep0_ring[slot]));
    cc = xhci_command(XHCI_TRB_ADDR_DEV, (uint64_t)(uintptr_t)g_in_ctx, 0,
                      XHCI_TRB_BSR, slot, NULL);
    console_printf("[usb-xhci] addr-dev bsr=1 cc=%d mps=%u\n",
                   (int64_t)cc, (uint64_t)mps, 0);
    if (cc != (int)XHCI_CC_SUCCESS)
        return -1;

    /* The descriptor request goes to address 0: BSR=1 left the device there. */
    xhci_get_desc_setup(setup, 0u, USB_DESC_DEVICE, 0u, 8u);
    rc = xhci_control(slot, mps, setup, dev8, 8u, 1);
    if (rc < 0 || dev8[1] != USB_DESC_DEVICE) {
        console_printf("[usb-xhci] slot %d: GET_DESCRIPTOR(device,8) failed "
                       "(rc=%d bDescriptorType=%u)\n",
                       (int64_t)slot, (int64_t)rc, (uint64_t)dev8[1]);
        return -1;
    }
    /* bMaxPacketSize0 is a byte for FS/HS and an EXPONENT for SuperSpeed
     * (9 = 512). Never copy the literal 9 into the MPS field. */
    mps_real = (uint16_t)dev8[7];
    if (speed == (int)XHCI_SPEED_SUPER) {
        if (mps_real >= 8u && mps_real <= 12u)
            mps_real = (uint16_t)(1u << mps_real);
        else
            mps_real = 512u;
    } else if (mps_real != 8u && mps_real != 16u && mps_real != 32u &&
               mps_real != 64u) {
        mps_real = xhci_default_mps(speed);
    }

    /* 4) Address Device pass 2 (BSR=0): the controller assigns address =
     *    slot id; the EP0 ring continues where pass 1 left it. */
    memset(g_in_ctx, 0, sizeof(g_in_ctx));
    xhci_icc_flags(1u | 2u, 0);
    xhci_slot_ctx_fill((uint8_t)speed, (uint8_t)port, 1u);
    xhci_ep0_ctx_fill(mps_real, xhci_ring_deq(&g_ep0_ring[slot]));
    cc = xhci_command(XHCI_TRB_ADDR_DEV, (uint64_t)(uintptr_t)g_in_ctx, 0,
                      0, slot, NULL);
    console_printf("[usb-xhci] addr-dev bsr=0 cc=%d mps=%u\n",
                   (int64_t)cc, (uint64_t)mps_real, 0);
    if (cc != (int)XHCI_CC_SUCCESS)
        return -1;

    /* Save the slot context the controller now knows: Configure Endpoint reuses
     * it (only Context Entries changes). */
    {
        const uint32_t *out_sc =
            (const uint32_t *)(const void *)g_dev_ctx[slot];

        slot_ctx[0] = out_sc[0];
        slot_ctx[1] = out_sc[1];
        slot_ctx[2] = out_sc[2];
        slot_ctx[3] = 0;
    }

    /* 5) Full device descriptor (idVendor/idProduct for the log). */
    xhci_get_desc_setup(setup, 0u, USB_DESC_DEVICE, 0u, 18u);
    rc = xhci_control(slot, mps_real, setup, dev8, 18u, 1);
    if (rc >= 18) {
        vid = (uint32_t)dev8[8] | ((uint32_t)dev8[9] << 8);
        pid = (uint32_t)dev8[10] | ((uint32_t)dev8[11] << 8);
    }

    /* 6) Configuration descriptor: 9 bytes for wTotalLength, then the whole
     *    thing (interfaces + endpoints + HID descriptors). */
    xhci_get_desc_setup(setup, 0u, USB_DESC_CONFIG, 0u, 9u);
    rc = xhci_control(slot, mps_real, setup, cfg9, 9u, 1);
    if (rc < 9 || cfg9[1] != USB_DESC_CONFIG) {
        console_printf("[usb-xhci] slot %d: GET_DESCRIPTOR(config,9) failed "
                       "(rc=%d)\n", (int64_t)slot, (int64_t)rc, 0);
        return -1;
    }
    total = (uint32_t)cfg9[2] | ((uint32_t)cfg9[3] << 8);
    if (total < 9u)
        total = 9u;
    if (total > XHCI_CTL_BUF_BYTES)
        total = XHCI_CTL_BUF_BYTES;
    xhci_get_desc_setup(setup, 0u, USB_DESC_CONFIG, 0u, (uint16_t)total);
    rc = xhci_control(slot, mps_real, setup, g_ctl_buf, total, 1);
    if (rc < 9) {
        console_printf("[usb-xhci] slot %d: GET_DESCRIPTOR(config,%u) failed "
                       "(rc=%d)\n", (int64_t)slot, (uint64_t)total, (int64_t)rc);
        return -1;
    }

    memset(&cand, 0, sizeof(cand));
    if (xhci_parse_config(g_ctl_buf, total, &cfg_value, &cand) != 0) {
        console_printf("[usb-xhci] slot %d: device has no HID interface\n",
                       (int64_t)slot, 0, 0);
        return -2;
    }

    if (cand.ep == 0u) {
        console_printf("[usb-xhci] slot %d: HID interface %u has no interrupt "
                       "IN endpoint (skipped)\n",
                       (int64_t)slot, (uint64_t)cand.iface, 0);
        return -2;
    }

    if (!cand.boot) {
        /* Not a boot interface: prove the report descriptor is readable and log
         * its length, but do not claim the device (no HID report parser). */
        uint32_t rd_len = cand.report_len;
        uint32_t probe = (rd_len > 64u) ? 64u : rd_len;
        int rd_read = 0;

        if (probe > 0u) {
            xhci_get_desc_setup(setup, 1u, USB_DESC_HID_REPORT, cand.iface,
                                (uint16_t)probe);
            rd_read = xhci_control(slot, mps_real, setup, g_ctl_buf, probe, 1);
            if (rd_read < 0)
                rd_read = 0;
        }
        console_printf("[usb-xhci] hid slot=%d iface=%u class=3 sub=%u "
                       "proto=%u (not a boot interface)\n",
                       (int64_t)slot, (uint64_t)cand.iface,
                       (uint64_t)cand.sub, (uint64_t)cand.proto);
        console_printf("[usb-xhci] report descriptor len=%u read=%u "
                       "(not boot: reports are not decoded)\n",
                       (uint64_t)rd_len, (uint64_t)rd_read, 0);
        return -2;
    }

    /* 7) SET_CONFIGURATION then Configure Endpoint for the interrupt IN
     *    endpoint (DCI = 2 * ep + 1 for IN). */
    if (xhci_set_config(slot, mps_real, cfg_value) != 0) {
        console_printf("[usb-xhci] slot %d: SET_CONFIGURATION(%u) failed\n",
                       (int64_t)slot, (uint64_t)cfg_value, 0);
        return -1;
    }

    idx = xhci_dev_free_slot();
    if (idx < 0) {
        console_printf("[usb-xhci] no free device slot (%u max)\n",
                       (uint64_t)USB_XHCI_MAX_DEV, 0, 0);
        return -1;
    }

    {
        const uint8_t dci = (uint8_t)(2u * cand.ep + 1u);
        uint16_t ep_mps = (cand.mps != 0u) ? cand.mps : mps_real;

        xhci_ring_init(&g_intr_ring[slot], g_intr_ring_mem[slot],
                       XHCI_XFER_TRBS);
        cc = xhci_configure_ep(slot, dci, 1, slot_ctx, (uint8_t)speed,
                               (uint8_t)port, ep_mps,
                               xhci_ring_deq(&g_intr_ring[slot]),
                               cand.interval);
        if (cc != (int)XHCI_CC_SUCCESS) {
            console_printf("[usb-xhci] slot %d: Configure Endpoint failed "
                           "(cc=%d dci=%u)\n",
                           (int64_t)slot, (int64_t)cc, (uint64_t)dci);
            return -1;
        }

        memset(&g_dev[idx], 0, sizeof(g_dev[idx]));
        g_dev[idx].used = 1;
        g_dev[idx].index = idx;
        g_dev[idx].kind = (cand.proto == HID_PROTO_KEYBOARD) ?
                          USB_HID_KIND_KEY : USB_HID_KIND_MOUSE;
        g_dev[idx].speed = speed;
        g_dev[idx].slot = (uint8_t)slot;
        g_dev[idx].port = (uint8_t)port;
        g_dev[idx].iface = cand.iface;
        g_dev[idx].ep = cand.ep;
        g_dev[idx].dci = dci;
        g_dev[idx].mps = ep_mps;
        g_dev[idx].interval = cand.interval;
        g_dev[idx].report_len = (g_dev[idx].kind == USB_HID_KIND_KEY) ? 8u : 3u;
        g_dev[idx].slot_ctx[0] = slot_ctx[0];
        g_dev[idx].slot_ctx[1] = slot_ctx[1];
        g_dev[idx].slot_ctx[2] = slot_ctx[2];
        g_dev[idx].slot_ctx[3] = 0;
        g_dev[idx].armed = 0;

        /* 8) Boot protocol + no auto-repeat. Best effort: a device that STALLs
         *    these still reports, so only log nothing here. */
        xhci_class_setup(setup, HID_REQ_SET_PROTOCOL, 0u, cand.iface);
        (void)xhci_control(slot, mps_real, setup, NULL, 0u, 0);
        xhci_class_setup(setup, HID_REQ_SET_IDLE, 0u, cand.iface);
        (void)xhci_control(slot, mps_real, setup, NULL, 0u, 0);

        snprintf(g_dev[idx].name, sizeof(g_dev[idx].name),
                 "usb-xhci-%s(slot=%u,ep=0x%x)",
                 g_dev[idx].kind == USB_HID_KIND_KEY ? "kbd" : "mouse",
                 (unsigned)slot, (unsigned)(0x80u | cand.ep));

        console_printf("[usb-xhci] %s slot=%d iface=%u ep=0x%x mps=%u "
                       "interval=%u\n",
                       (uint64_t)(uintptr_t)(g_dev[idx].kind == USB_HID_KIND_KEY ?
                                             "kbd" : "mouse"),
                       (int64_t)slot, (uint64_t)cand.iface,
                       (uint64_t)(0x80u | cand.ep), (uint64_t)ep_mps,
                       (uint64_t)cand.interval);
        console_printf("[usb-xhci] device addr=%u speed=%s mps=%u "
                       "vendor=%04x product=%04x\n",
                       (uint64_t)slot, (uint64_t)(uintptr_t)xhci_speed_name(speed),
                       (uint64_t)mps_real, (uint64_t)vid, (uint64_t)pid);
        console_printf("[usb-xhci] device report_len=%u pid=%04x\n",
                       (uint64_t)cand.report_len, (uint64_t)pid, 0);
        if (announce) {
            console_printf("[usb-xhci] hotplug: new HID on port %u slot %d\n",
                           (uint64_t)port, (int64_t)slot, 0);
        }
    }
    return 0;
}

/* ===================== controller bring-up ===================== */
static int xhci_bios_handoff(void)
{
    const uint32_t hcc = xhci_read32(XHCI_CAP_HCCPARAMS1);
    uint32_t xecp = (hcc >> 16) & 0xFFFFu;
    uint32_t guard = 0;

    while (xecp != 0u && guard++ < 64u) {
        const uint32_t off = xecp << 2;
        const uint32_t cap = xhci_read32(off);

        if ((cap & 0xFFu) == 1u) {          /* USBLEGSUP */
            if ((cap & (1u << 16)) != 0u) { /* BIOS owns the controller */
                uint64_t deadline = xhci_now_ns() + 1000000000ull;
                uint32_t spins = 0;
                uint32_t v = cap;

                xhci_write32(off, v | (1u << 24));    /* claim: OS owned */
                for (;;) {
                    v = xhci_read32(off);
                    if ((v & (1u << 16)) == 0u) {
                        console_printf("[usb-xhci] BIOS->OS handoff claimed "
                                       "legsup=%x\n", (uint64_t)v, 0, 0);
                        break;
                    }
                    if (xhci_expired(deadline, &spins)) {
                        console_printf("[usb-xhci] BIOS->OS handoff TIMEOUT "
                                       "legsup=%x\n", (uint64_t)v, 0, 0);
                        break;
                    }
                    xhci_delay_us(200u);
                }
            }
            /* Clear the SMI enables the BIOS may have armed. */
            if ((cap & (1u << 24)) != 0u || (cap & (1u << 16)) != 0u) {
                /* nothing else required: the OS-owned bit stops the BIOS from
                 * touching the controller again */
            }
            return 0;
        }
        {
            const uint32_t next = (cap >> 8) & 0xFFu;

            if (next == 0u)
                break;
            xecp += next;
        }
    }
    return 0;
}

static int xhci_halt_and_reset(void)
{
    uint32_t v;
    uint64_t deadline;
    uint32_t spins = 0;

    /* Make sure the controller is stopped before resetting it. */
    v = xhci_read32(g_op + XHCI_OP_USBCMD);
    xhci_write32(g_op + XHCI_OP_USBCMD, v & ~XHCI_CMD_RS);
    xhci_delay_ms(2u);

    xhci_write32(g_op + XHCI_OP_USBCMD, XHCI_CMD_HCRST);
    deadline = xhci_now_ns() + 500000000ull;      /* 500 ms */
    for (;;) {
        v = xhci_read32(g_op + XHCI_OP_USBCMD);
        if ((v & XHCI_CMD_HCRST) == 0u)
            break;
        if (xhci_expired(deadline, &spins)) {
            console_printf("[usb-xhci] reset HCRST TIMEOUT usbcmd=%x\n",
                           (uint64_t)v, 0, 0);
            return -1;
        }
        xhci_delay_us(200u);
    }
    /* Spec: wait 5 ms after HCRST clears, then CNR must be 0. */
    xhci_delay_ms(5u);
    spins = 0;
    deadline = xhci_now_ns() + 200000000ull;
    for (;;) {
        v = xhci_read32(g_op + XHCI_OP_USBSTS);
        if ((v & XHCI_STS_CNR) == 0u)
            break;
        if (xhci_expired(deadline, &spins)) {
            console_printf("[usb-xhci] reset: controller not ready "
                           "usbsts=%x\n", (uint64_t)v, 0, 0);
            return -1;
        }
        xhci_delay_us(200u);
    }
    console_printf("[usb-xhci] reset HCRST ok usbcmd=%x usbsts=%x\n",
                   (uint64_t)xhci_read32(g_op + XHCI_OP_USBCMD),
                   (uint64_t)xhci_read32(g_op + XHCI_OP_USBSTS), 0);
    return 0;
}

static int xhci_setup_rings(void)
{
    uint32_t hcs2 = xhci_read32(XHCI_CAP_HCSPARAMS2);
    uint32_t scratch = (hcs2 >> 27) & 0x1Fu;
    uint32_t i;

    /* Command ring: 256 TRBs by specification. */
    xhci_ring_init(&g_cmd_ring, g_cmd_ring_mem, XHCI_CMD_TRBS);

    /* Event ring + ERST. */
    memset(g_ev_ring_mem, 0, sizeof(g_ev_ring_mem));
    g_ev_idx = 0;
    g_ev_cycle = 1u;
    g_erst[0] = (uint64_t)(uintptr_t)g_ev_ring_mem;
    g_erst[1] = (uint64_t)XHCI_EV_TRBS;

    /* DCBAA: entry 0 is the scratchpad pointer array when scratchpads exist. */
    memset(g_dcbaa, 0, sizeof(g_dcbaa));
    if (scratch > 0u) {
        if (scratch > XHCI_SCRATCH_MAX) {
            console_printf("[usb-xhci] wanted %u scratchpad pages, capping at "
                           "%u\n", (uint64_t)scratch,
                           (uint64_t)XHCI_SCRATCH_MAX, 0);
            scratch = XHCI_SCRATCH_MAX;
        }
        for (i = 0; i < scratch; i++)
            g_scratch_arr[i] = (uint64_t)(uintptr_t)g_scratch_pages[i];
        g_dcbaa[0] = (uint64_t)(uintptr_t)g_scratch_arr;
    }
    for (i = 0; i <= XHCI_MAX_SLOTS; i++)
        g_dcbaa[i + 1u] = (uint64_t)(uintptr_t)g_dev_ctx[i];

    xhci_write64(g_op + XHCI_OP_DCBAAP, (uint64_t)(uintptr_t)g_dcbaa);
    xhci_write32(g_op + XHCI_OP_CONFIG,
                 (g_max_slots < XHCI_MAX_SLOTS) ? g_max_slots : XHCI_MAX_SLOTS);

    /* CRCR: command ring address + RCS (the ring cycle state). */
    xhci_write64(g_op + XHCI_OP_CRCR,
                 (uint64_t)(uintptr_t)g_cmd_ring_mem | 1ull);

    /* Interrupter 0: ERSTSZ / ERSTBA / ERDP. */
    xhci_write32(g_rt + XHCI_IR0_OFF + XHCI_IR_ERSTSZ, 1u);
    xhci_write64(g_rt + XHCI_IR0_OFF + XHCI_IR_ERSTBA,
                 (uint64_t)(uintptr_t)g_erst);
    xhci_write64(g_rt + XHCI_IR0_OFF + XHCI_IR_ERDP,
                 (uint64_t)(uintptr_t)g_ev_ring_mem);

    console_printf("[usb-xhci] rings cmd=%x erst=%x event=%x dcbaa=%x "
                   "scratchpad=%u\n",
                   (uint64_t)(uintptr_t)g_cmd_ring_mem,
                   (uint64_t)(uintptr_t)g_erst,
                   (uint64_t)(uintptr_t)g_ev_ring_mem,
                   (uint64_t)(uintptr_t)g_dcbaa, (uint64_t)scratch);
    console_printf("[usb-xhci] dcbaa=%x scratch=%u ctx_size=%u\n",
                   (uint64_t)(uintptr_t)g_dcbaa, (uint64_t)scratch,
                   (uint64_t)g_ctx_size);
    return 0;
}

static int xhci_start(void)
{
    uint32_t v;
    uint64_t deadline;
    uint32_t spins = 0;

    xhci_write32(g_op + XHCI_OP_USBCMD, XHCI_CMD_RS);
    console_printf("[usb-xhci] run usbcmd=%x usbsts=%x crcr=%x\n",
                   (uint64_t)xhci_read32(g_op + XHCI_OP_USBCMD),
                   (uint64_t)xhci_read32(g_op + XHCI_OP_USBSTS),
                   (uint64_t)xhci_read64(g_op + XHCI_OP_CRCR));

    /* Wait for HCH (Halted) to clear: the controller is running. */
    deadline = xhci_now_ns() + 200000000ull;
    for (;;) {
        v = xhci_read32(g_op + XHCI_OP_USBSTS);
        if ((v & XHCI_STS_HCH) == 0u)
            break;
        if (xhci_expired(deadline, &spins)) {
            console_printf("[usb-xhci] run TIMEOUT usbsts=%x\n",
                           (uint64_t)v, 0, 0);
            return -1;
        }
        xhci_delay_us(200u);
    }
    g_ready = 1;
    return 0;
}

/* Try to drive one controller at BAR0 = base. Returns 0 when it is running. */
static int xhci_bringup(uint8_t bus, uint8_t dev, uint8_t fn, uint32_t base)
{
    uint32_t caplen;
    uint32_t hcs1;
    uint32_t hcc;
    uint32_t psz;
    uint32_t v;

    g_mmio = (volatile uint8_t *)(uintptr_t)base;

    if (mmu_map_mmio_identity((uint64_t)base, XHCI_MMIO_SPAN) != 0) {
        console_printf("[usb-xhci] mmu_map_mmio_identity(%x) failed\n",
                       (uint64_t)base, 0, 0);
        return -1;
    }

    caplen = (uint32_t)(*(volatile uint8_t *)(g_mmio + XHCI_CAP_CAPLENGTH));
    if (caplen < 0x20u || caplen > 0x400u) {
        console_printf("[usb-xhci] pci %u:%u.%u: absurd CAPLENGTH=0x%x "
                       "(not an xHCI controller)\n",
                       (uint64_t)bus, (uint64_t)dev, (uint64_t)fn);
        return -1;
    }
    g_op = caplen;
    hcs1 = xhci_read32(XHCI_CAP_HCSPARAMS1);
    hcc = xhci_read32(XHCI_CAP_HCCPARAMS1);
    g_max_slots = hcs1 & 0xFFu;
    g_max_ports = (hcs1 >> 24) & 0xFFu;
    g_ctx_size = ((hcc & 0x4u) != 0u) ? 64u : 32u;
    g_db = xhci_read32(XHCI_CAP_DBOFF) & ~0x3u;
    g_rt = xhci_read32(XHCI_CAP_RTSOFF) & ~0x1Fu;

    console_printf("[usb-xhci] pci %u:%u.%u bar0=%x caplen=0x%x\n",
                   (uint64_t)bus, (uint64_t)dev, (uint64_t)fn, (uint64_t)base,
                   (uint64_t)caplen);
    console_printf("[usb-xhci] hcs1=%x max_slots=%u max_ports=%u csz=%u\n",
                   (uint64_t)hcs1, (uint64_t)g_max_slots, (uint64_t)g_max_ports,
                   (uint64_t)g_ctx_size);
    console_printf("[usb-xhci] hcc=%x ver=0x%x ac64=%u dboff=%x rtsoff=%x\n",
                   (uint64_t)hcc,
                   (uint64_t)(*(volatile uint16_t *)(g_mmio + XHCI_CAP_HCIVERSION)),
                   (uint64_t)(hcc & 0x1u), (uint64_t)g_db, (uint64_t)g_rt);
    console_printf("[usb-xhci] dboff=0x%x rtsoff=0x%x ctx_size=%u\n",
                   (uint64_t)g_db, (uint64_t)g_rt, (uint64_t)g_ctx_size);

    /* 64-bit addressing is required for our identity-mapped high addresses;
     * QEMU always advertises AC64=1. A controller without it would place DMA
     * above 4 GiB and break - refuse honestly instead of corrupting memory. */
    if ((hcc & 0x1u) == 0u) {
        console_printf("[usb-xhci] controller lacks 64-bit addressing (AC64=0) "
                       "- unsupported\n", 0, 0, 0);
        return -1;
    }

    (void)xhci_bios_handoff();

    psz = xhci_read32(g_op + XHCI_OP_PAGESIZE);
    console_printf("[usb-xhci] pagesize=%x (4KiB supported=%u)\n",
                   (uint64_t)psz, (uint64_t)(psz & 1u), 0);

    if (xhci_halt_and_reset() != 0)
        return -1;

    /* The BAR may be re-read after reset; the MMIO map stays valid. */
    (void)xhci_setup_rings();

    if (xhci_start() != 0)
        return -1;

    /* Drain anything the firmware left in the event ring. */
    xhci_event_poll();

    v = xhci_read32(g_op + XHCI_OP_USBSTS);
    console_printf("[usb-xhci] controller running usbsts=%x\n",
                   (uint64_t)v, 0, 0);
    return 0;
}

/* Find the first xHCI controller on PCI and bring it up. */
static int xhci_probe(void)
{
    uint32_t bus;
    uint32_t dev;
    uint32_t fn;

    for (bus = 0; bus < 256u; bus++) {
        for (dev = 0; dev < 32u; dev++) {
            for (fn = 0; fn < 8u; fn++) {
                const uint32_t id = xhci_pci_read32((uint8_t)bus, (uint8_t)dev,
                                                   (uint8_t)fn, 0x00u);
                uint32_t rr;
                uint32_t cls;
                uint32_t bar;
                uint32_t cmd;

                if ((id & 0xFFFFu) == 0xFFFFu)
                    continue;
                rr = xhci_pci_read32((uint8_t)bus, (uint8_t)dev, (uint8_t)fn,
                                     0x08u);
                cls = rr >> 8;
                if (cls != 0x0C0330u)
                    continue;

                bar = xhci_pci_read32((uint8_t)bus, (uint8_t)dev, (uint8_t)fn,
                                      XHCI_PCI_BAR0);
                if ((bar & 0x1u) != 0u) {
                    console_printf("[usb-xhci] pci %u:%u.%u: BAR0 is an I/O BAR "
                                   "(%x) - unsupported\n",
                                   (uint64_t)bus, (uint64_t)dev, (uint64_t)fn);
                    continue;
                }
                bar &= ~0xFu;

                /* Bus master + memory space: DMA will not work without them. */
                cmd = xhci_pci_read32((uint8_t)bus, (uint8_t)dev, (uint8_t)fn,
                                      XHCI_PCI_CMD);
                xhci_pci_write32((uint8_t)bus, (uint8_t)dev, (uint8_t)fn,
                                 XHCI_PCI_CMD,
                                 cmd | XHCI_PCI_CMD_MEM | XHCI_PCI_CMD_BM);

                console_printf("[usb-xhci] found controller at pci %u:%u.%u "
                               "bar0=%x\n",
                               (uint64_t)bus, (uint64_t)dev, (uint64_t)fn,
                               (uint64_t)bar);
                if (xhci_bringup((uint8_t)bus, (uint8_t)dev, (uint8_t)fn,
                                 bar) == 0)
                    return 0;
                return -1;
            }
        }
    }
    return -1;
}

/* Enumerate every port that currently has a device. */
static int xhci_scan_ports(int announce)
{
    uint32_t port;
    int found = 0;

    for (port = 1; port <= g_max_ports && port <= XHCI_MAX_PORTS; port++) {
        const uint32_t psc = xhci_portsc(port);
        const int ccs = (psc & XHCI_PORT_CCS) ? 1 : 0;

        if (announce) {
            if (ccs && !g_port_ccs[port]) {
                g_port_ccs[port] = 1u;
                if (xhci_enumerate(port, 1) == 0)
                    found++;
            } else if (!ccs && g_port_ccs[port]) {
                int i;

                g_port_ccs[port] = 0u;
                for (i = 0; i < (int)USB_XHCI_MAX_DEV; i++) {
                    if (g_dev[i].used && g_dev[i].port == (uint8_t)port) {
                        g_dev[i].used = 0;
                        g_dev[i].armed = 0;
                        console_printf("[usb-xhci] unplug: port %u "
                                       "(slot %d released)\n",
                                       (uint64_t)port,
                                       (int64_t)g_dev[i].slot, 0);
                    }
                }
            }
            continue;
        }

        g_port_ccs[port] = (uint8_t)ccs;
        if (!ccs)
            continue;
        /* Do not re-enumerate a port whose device is already claimed. */
        {
            int i;
            int claimed = 0;

            for (i = 0; i < (int)USB_XHCI_MAX_DEV; i++) {
                if (g_dev[i].used && g_dev[i].port == (uint8_t)port)
                    claimed = 1;
            }
            if (claimed)
                continue;
        }
        if (xhci_enumerate(port, 0) == 0)
            found++;
    }
    return found;
}

/* ===================== public API ===================== */
int usb_xhci_init(void)
{
    int i;

    if (g_inited)
        return usb_xhci_count();
    g_inited = 1;

    memset(g_dev, 0, sizeof(g_dev));
    if (xhci_probe() != 0) {
        g_no_controller = 1;
        g_ready = 0;
        console_printf("[usb-xhci] no controller (USB 3.x keyboard/mouse "
                       "input unavailable, PS/2 path unaffected)\n");
        return 0;
    }

    (void)xhci_scan_ports(0);

    for (i = 0; i < (int)USB_XHCI_MAX_DEV; i++) {
        if (g_dev[i].used) {
            console_printf("[usb-xhci] input device %d: %s\n",
                           (uint64_t)i, (uint64_t)(uintptr_t)g_dev[i].name, 0);
        }
    }
    console_printf("[usb-xhci] %u boot HID device(s) claimed\n",
                   (uint64_t)usb_xhci_count(), 0, 0);
    return usb_xhci_count();
}

int usb_xhci_present(void)
{
    return usb_xhci_count() > 0 ? 1 : 0;
}

int usb_xhci_count(void)
{
    int i;
    int n = 0;

    for (i = 0; i < (int)USB_XHCI_MAX_DEV; i++) {
        if (g_dev[i].used)
            n++;
    }
    return n;
}

int usb_xhci_kind(int i)
{
    if (i < 0 || i >= (int)USB_XHCI_MAX_DEV || !g_dev[i].used)
        return USB_HID_KIND_NONE;
    return g_dev[i].kind;
}

const char *usb_xhci_name(int i)
{
    if (i < 0 || i >= (int)USB_XHCI_MAX_DEV || !g_dev[i].used)
        return "-";
    return g_dev[i].name;
}

int usb_xhci_poll(void)
{
    int handled = 0;
    int i;

    if (!g_inited) {
        (void)usb_xhci_init();
        return 0;
    }
    if (!g_ready || g_no_controller)
        return 0;

    xhci_event_poll();

    /* Re-arm at most one idle endpoint per call (round robin). A device that
     * already has a TRB in flight is NAKing: leave it alone. */
    for (i = 0; i < (int)USB_XHCI_MAX_DEV; i++) {
        const uint32_t idx = (g_rr + (uint32_t)i) % USB_XHCI_MAX_DEV;
        struct xhci_dev *d = &g_dev[idx];

        if (!d->used || d->kind == USB_HID_KIND_OTHER || d->armed != 0ull)
            continue;
        xhci_arm_intr(d);
        g_rr = (idx + 1u) % USB_XHCI_MAX_DEV;
        handled++;
        break;
    }
    return handled;
}

void usb_xhci_idle(void)
{
    if (!g_inited) {
        (void)usb_xhci_init();
        if (!g_inited)
            return;
    }
    if (!g_ready || g_no_controller)
        return;

    g_idle_calls++;
    /* Root-port scan: immediately when the controller raised a port status
     * change event, otherwise every 64 idle iterations (a few MMIO reads when
     * nothing changed). */
    if (g_port_ev != 0) {
        g_port_ev = 0;
        (void)xhci_scan_ports(1);
    } else if ((g_idle_calls & 0x3Fu) == 0u) {
        (void)xhci_scan_ports(1);
    }
    (void)usb_xhci_poll();
}

int usb_xhci_scan(void)
{
    if (!g_inited) {
        (void)usb_xhci_init();
        if (!g_inited)
            return 0;
    }
    if (!g_ready || g_no_controller)
        return 0;
    xhci_event_poll();
    (void)xhci_scan_ports(1);
    return usb_xhci_count();
}
