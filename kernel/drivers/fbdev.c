/* SutureOS W3: /dev/fb0. See fbdev.h for the contract.
 *
 * Written for SutureOS (GPL-3.0) against the Linux fbdev ABI as documented in
 * docs/kernel-userland-split.md §4.2.  No third-party driver code was copied;
 * the struct layouts are the published Linux ABI.
 *
 * Where the mode comes from: the boot path already parsed the firmware/VBE
 * framebuffer (and virtio-gpu may have replaced it) into the kernel globals
 * `limine_fb_addr/width/height/pitch/bpp` (kernel/main/limine.c).  fbdev reads
 * those instead of duplicating hardware probing, so it always describes the
 * scanout that fbcon/term/the Rust shell are actually drawing into.
 */
#include "fbdev.h"

#include <stitch/console.h>
#include <stitch/string.h>

#include "mmu.h"      /* mmu_walk / mmu_prepare_user_range / PTE_* / mmu_flush_tlb */
#include "el0_validate.h"

/* The active scanout, owned by the boot path (kernel/main/limine.c). */
extern uint64_t limine_fb_addr;
extern uint64_t limine_fb_width;
extern uint64_t limine_fb_height;
extern uint64_t limine_fb_pitch;
extern uint64_t limine_fb_bpp;

#define EPERM_  1
#define EFAULT_ 14
#define EBUSY_  16
#define EINVAL_ 22
#define ENODEV_ 19
#define ENOSYS_ 38
#define EBADF_  9
#define ENOMEM_ 12

#define MAP_SHARED_    0x01u
#define MAP_PRIVATE_   0x02u
#define MAP_ANONYMOUS_ 0x20u
#define PROT_WRITE_    0x2u

/* User VA window for the framebuffer mapping.  docs/.../§3 puts the mmap window
 * at 0x50000000..0x70000000 (USER_MMAP_START..USER_MMAP_MAX); 0x60000000 sits in
 * the middle of it and is far away from the user code/stack window at
 * 0x40000000, so a fixed hint cannot collide with the image.  A caller that
 * passes its own (page-aligned) address still wins. */
#define FBDEV_MAP_VA_HINT 0x60000000ull

static int      g_holders;           /* 0 or 1: single-holder device */
static uint64_t g_map_va;
static uint64_t g_map_len;
static int      g_mapped;
static uint64_t g_write_off;         /* write() cursor inside the mapping */

static int fbdev_ready(void)
{
    return limine_fb_addr != 0 && limine_fb_width != 0 && limine_fb_height != 0 &&
           (limine_fb_bpp == 24 || limine_fb_bpp == 32);
}

uint64_t fbdev_smem_len(void)
{
    if (!fbdev_ready()) return 0;
    return limine_fb_pitch * limine_fb_height;
}

const char *fbdev_mode_text(void)
{
    static char text[64];
    uint32_t p = 0;
    char num[12];
    int n = 0, i;
    uint64_t v = limine_fb_width;

    /* "1024x768 32bpp pitch=4096" built without a printf dependency so it can be
     * used from the open path before/after console state, and so it is a plain
     * constant string for the log. */
    do { num[n++] = (char)('0' + (int)(v % 10u)); v /= 10u; } while (v && n < 11);
    for (i = n - 1; i >= 0 && p < 20u; i--) text[p++] = num[i];
    text[p++] = 'x';
    v = limine_fb_height; n = 0;
    do { num[n++] = (char)('0' + (int)(v % 10u)); v /= 10u; } while (v && n < 11);
    for (i = n - 1; i >= 0 && p < 20u; i--) text[p++] = num[i];
    text[p++] = ' ';
    v = limine_fb_bpp; n = 0;
    do { num[n++] = (char)('0' + (int)(v % 10u)); v /= 10u; } while (v && n < 11);
    for (i = n - 1; i >= 0 && p < 28u; i--) text[p++] = num[i];
    {
        const char *bpp = "bpp pitch=";
        while (*bpp && p < 40u) text[p++] = *bpp++;
    }
    v = limine_fb_pitch; n = 0;
    do { num[n++] = (char)('0' + (int)(v % 10u)); v /= 10u; } while (v && n < 11);
    for (i = n - 1; i >= 0 && p < 60u; i--) text[p++] = num[i];
    text[p] = '\0';
    return text;
}

int fbdev_present(void)
{
    return fbdev_ready();
}

int fbdev_holders(void)
{
    return g_holders;
}

uint64_t fbdev_mapped_va(void)
{
    return g_mapped ? g_map_va : 0;
}

int fbdev_open(void)
{
    if (!fbdev_ready()) return -ENODEV_;
    if (g_holders != 0) return -EBUSY_;      /* single holder, per contract */
    g_holders = 1;
    g_mapped = 0;
    g_map_va = 0;
    g_map_len = 0;
    g_write_off = 0;
    return 0;
}

int fbdev_close(void)
{
    if (g_holders == 0) return -EBADF_;
    /* The user mapping stays in the page tables (there is no per-device unmap
     * API in this kernel yet); we only drop the device state.  The next open
     * resets the write cursor and requires a fresh mmap before write(). */
    g_holders = 0;
    g_mapped = 0;
    g_map_va = 0;
    g_map_len = 0;
    g_write_off = 0;
    return 0;
}

/* ---- ioctl --------------------------------------------------------------- */
static void fbdev_fill_var(struct fbdev_var_screeninfo *v)
{
    memset(v, 0, sizeof(*v));
    v->xres = (uint32_t)limine_fb_width;
    v->yres = (uint32_t)limine_fb_height;
    v->xres_virtual = (uint32_t)limine_fb_width;
    v->yres_virtual = (uint32_t)limine_fb_height;
    v->bits_per_pixel = (uint32_t)limine_fb_bpp;
    if (limine_fb_bpp == 32) {
        v->red.offset = 16;   v->red.length = 8;
        v->green.offset = 8;  v->green.length = 8;
        v->blue.offset = 0;   v->blue.length = 8;
        v->transp.offset = 24; v->transp.length = 8;
    } else {                  /* 24bpp: 3 bytes per pixel, no alpha */
        v->red.offset = 16;   v->red.length = 8;
        v->green.offset = 8;  v->green.length = 8;
        v->blue.offset = 0;   v->blue.length = 8;
    }
    v->width = (uint32_t)limine_fb_width;
    v->height = (uint32_t)limine_fb_height;
}

static void fbdev_fill_fix(struct fbdev_fix_screeninfo *f)
{
    memset(f, 0, sizeof(*f));
    {
        const char *id = "SutureOS fb0";
        uint32_t i = 0;
        while (id[i] != '\0' && i < sizeof(f->id)) { f->id[i] = id[i]; i++; }
    }
    f->smem_start = limine_fb_addr;
    f->smem_len = (uint32_t)fbdev_smem_len();
    f->type = 0;                         /* FB_TYPE_PACKED_PIXELS */
    f->visual = FB_VISUAL_TRUECOLOR;
    f->xpanstep = 0;
    f->ypanstep = 0;
    f->ywrapstep = 0;
    f->line_length = (uint32_t)limine_fb_pitch;
    f->mmio_start = 0;
    f->mmio_len = 0;
    f->accel = FB_ACCEL_NONE;
    f->capabilities = 0;
}

int fbdev_ioctl(uint64_t cmd, uint64_t arg)
{
    void *p = (void *)(uintptr_t)arg;

    switch (cmd) {
    case FBIOGET_VSCREENINFO: {
        struct fbdev_var_screeninfo v;
        if (!p || !el0_ptr_ok(arg, sizeof(v)))
            return -EFAULT_;
        fbdev_fill_var(&v);
        memcpy(p, &v, sizeof(v));
        return 0;
    }
    case FBIOGET_FSCREENINFO: {
        struct fbdev_fix_screeninfo f;
        if (!p || !el0_ptr_ok(arg, sizeof(f)))
            return -EFAULT_;
        fbdev_fill_fix(&f);
        memcpy(p, &f, sizeof(f));
        return 0;
    }
    case FBIOPUT_VSCREENINFO: {
        struct fbdev_var_screeninfo want;
        struct fbdev_var_screeninfo cur;
        if (!p || !el0_ptr_ok(arg, sizeof(want)))
            return -EFAULT_;
        memcpy(&want, p, sizeof(want));
        fbdev_fill_var(&cur);
        /* Only the exact current mode is accepted: silently switching the panel
         * geometry under fbcon/term/the GUI is not something a driver may do. */
        if (want.xres != cur.xres || want.yres != cur.yres ||
            want.xres_virtual != cur.xres_virtual ||
            want.yres_virtual != cur.yres_virtual ||
            want.bits_per_pixel != cur.bits_per_pixel ||
            want.xoffset != 0 || want.yoffset != 0) {
            return -EINVAL_;
        }
        return 0;
    }
    case FBIOBLANK:
        /* QEMU has no real DPMS/blank path (vblank itself is fake too, see
         * docs: the 0x3DA retrace bit is not a vblank signal), so this is
         * honestly unsupported instead of pretending to blank. */
        return -ENOSYS_;
    default:
        return -25;                      /* -ENOTTY */
    }
}

/* ---- mmap ---------------------------------------------------------------- */
int fbdev_mmap(uint64_t addr, uint64_t len, uint64_t prot, uint64_t flags,
               uint64_t offset, uint64_t *out_va)
{
    const uint64_t smem_len = fbdev_smem_len();
    uint64_t va, pages, i;
    uint64_t *pml4;

    if (g_holders == 0) return -EBADF_;
    if (!fbdev_ready()) return -ENODEV_;
    /* Contract §4.2: MAP_SHARED only, offset 0, len <= smem_len. */
    if ((flags & MAP_SHARED_) == 0) return -EINVAL_;
    if ((flags & (MAP_PRIVATE_ | MAP_ANONYMOUS_)) != 0) return -EINVAL_;
    if (offset != 0) return -EINVAL_;
    if (len == 0 || len > smem_len) return -EINVAL_;
    if ((limine_fb_addr & 0xFFFull) != 0) {
        /* The framebuffer base is not page aligned: mapping it would shift every
         * pixel by the misalignment, so refuse instead of drawing garbage. */
        console_printf("[fbdev] framebuffer base 0x%x is not 4 KiB aligned\n",
                       limine_fb_addr);
        return -EINVAL_;
    }

    len = (len + 4095ull) & ~4095ull;   /* map whole pages */
    va = addr ? (addr & ~4095ull) : FBDEV_MAP_VA_HINT;
    pages = len / 4096ull;

    if (mmu_prepare_user_range(va, pages) != 0) {
        console_printf("[fbdev] mmap: cannot build page tables for 0x%x (%u pages)\n",
                       va, pages);
        return -ENOMEM_;
    }

    pml4 = (uint64_t *)(uintptr_t)(read_cr3() & ~0xFFFull);
    for (i = 0; i < pages; i++) {
        uint64_t *pte = mmu_walk(pml4, 0, va + i * 4096ull, 0);
        if (pte == NULL) return -ENOMEM_;
        /* Re-mapping the same window is allowed (a program may open/mmap twice
         * after close): the PTE is rewritten with the framebuffer page. */
        *pte = (limine_fb_addr + i * 4096ull) |
               PTE_P | PTE_U | PTE_PWT | PTE_PCD;
        /* PWT|PCD: write-through + cache-disabled. Without them the CPU
         * writes into its cache and the scanout never sees the pixels
         * (measured on QEMU's std-VGA LFB via the earlier fb_map experiment). */
        if ((prot & PROT_WRITE_) != 0) *pte |= PTE_W;
    }
    mmu_flush_tlb();

    g_mapped = 1;
    g_map_va = va;
    g_map_len = len;
    g_write_off = 0;
    if (out_va) *out_va = va;
    return 0;
}

int fbdev_write(const void *buf, uint64_t len)
{
    const uint64_t smem_len = fbdev_smem_len();
    uint64_t n;

    if (!g_mapped) return -EFAULT_;      /* contract: write before mmap fails */
    if (!buf || len == 0) return -EINVAL_;
    if (!el0_ptr_ok((uint64_t)(uintptr_t)buf, len)) return -EFAULT_;
    if (g_write_off >= smem_len) return 0;
    n = smem_len - g_write_off;
    if (n > len) n = len;
    memcpy((void *)(uintptr_t)(g_map_va + g_write_off), buf, n);
    g_write_off += n;
    return (int)n;
}

int fbdev_poll(void)
{
    /* The framebuffer is always writable and never readable as an event
     * source, so poll() reports POLLOUT. */
    return 0x0004;                       /* POLLOUT */
}
