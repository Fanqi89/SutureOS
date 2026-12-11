/* SutureOS W3: /dev/fb0 — the framebuffer as a real character device.
 *
 * Contract (docs/kernel-userland-split.md §4.2, the single source of truth):
 *   open              "/dev/fb0", ONE holder only; a second open returns -EBUSY
 *   FBIOGET_VSCREENINFO 0x4600  struct fb_var_screeninfo
 *   FBIOGET_FSCREENINFO 0x4602  struct fb_fix_screeninfo
 *   FBIOPUT_VSCREENINFO 0x4601  only the current mode, otherwise -EINVAL
 *   FBIOBLANK          0x4611   -ENOSYS (QEMU cannot really blank; honest answer)
 *   mmap              MAP_SHARED + offset 0, len <= smem_len; the physical
 *                     framebuffer is mapped into the process with PTE_PWT|PCD
 *                     (uncached: cached writes would not show up on the panel)
 *   write             after mmap: bytes go to the mapped window at a write
 *                     cursor; WITHOUT a mapping it is -EFAULT by contract.
 *
 * The struct layouts below are Linux's (x86_64, natural alignment); userland
 * test programs redeclare them identically, which is exactly the ABI: any
 * mismatch and the ioctl returns data the program cannot interpret.
 */
#ifndef SUTUREOS_FBDEV_H
#define SUTUREOS_FBDEV_H

#include <stitch/types.h>

/* ---- Linux ioctl numbers (fb.h) ------------------------------------------ */
#define FBIOGET_VSCREENINFO 0x4600u
#define FBIOPUT_VSCREENINFO 0x4601u
#define FBIOGET_FSCREENINFO 0x4602u
#define FBIOBLANK           0x4611u

/* fb_var_screeninfo: 160 bytes (Linux x86_64 layout) */
struct fbdev_bitfield {
    uint32_t offset;
    uint32_t length;
    uint32_t msb_right;
};

struct fbdev_var_screeninfo {
    uint32_t xres;               /* +0   */
    uint32_t yres;               /* +4   */
    uint32_t xres_virtual;       /* +8   */
    uint32_t yres_virtual;       /* +12  */
    uint32_t xoffset;             /* +16  */
    uint32_t yoffset;             /* +20  */
    uint32_t bits_per_pixel;      /* +24  */
    uint32_t grayscale;           /* +28  */
    struct fbdev_bitfield red;     /* +32  */
    struct fbdev_bitfield green;   /* +44  */
    struct fbdev_bitfield blue;    /* +56  */
    struct fbdev_bitfield transp;  /* +68  */
    uint32_t nonstd;              /* +80  */
    uint32_t activate;            /* +84  */
    uint32_t height;              /* +88  */
    uint32_t width;               /* +92  */
    uint32_t accel_flags;         /* +96  */
    uint32_t pixclock;            /* +100 */
    uint32_t left_margin;         /* +104 */
    uint32_t right_margin;        /* +108 */
    uint32_t upper_margin;        /* +112 */
    uint32_t lower_margin;        /* +116 */
    uint32_t hsync_len;           /* +120 */
    uint32_t vsync_len;           /* +124 */
    uint32_t sync;                /* +128 */
    uint32_t vmode;               /* +132 */
    uint32_t rotate;              /* +136 */
    uint32_t colorspace;          /* +140 */
    uint32_t reserved[4];         /* +144 */
};                                /* = 160 bytes */

/* fb_fix_screeninfo: 80 bytes (Linux x86_64 layout) */
struct fbdev_fix_screeninfo {
    char     id[16];              /* +0  */
    uint64_t smem_start;          /* +16 */
    uint32_t smem_len;            /* +24 */
    uint32_t type;                /* +28 */
    uint32_t type_aux;            /* +32 */
    uint32_t visual;              /* +36 */
    uint16_t xpanstep;            /* +40 */
    uint16_t ypanstep;            /* +42 */
    uint16_t ywrapstep;           /* +44 */
    uint32_t line_length;         /* +48 */
    uint64_t mmio_start;          /* +56 */
    uint32_t mmio_len;            /* +64 */
    uint32_t accel;               /* +68 */
    uint16_t capabilities;        /* +72 */
    uint16_t reserved[2];         /* +74 */
};                                /* = 80 bytes */

#define FB_VISUAL_TRUECOLOR 2u
#define FB_ACCEL_NONE       0u

/* ---- driver API (called by kernel/syscall/dev_io.c only) ----------------- */
int  fbdev_present(void);
int  fbdev_open(void);                    /* 0, or -EBUSY / -ENODEV          */
int  fbdev_close(void);                   /* 0, or -EBADF                    */
int  fbdev_ioctl(uint64_t cmd, uint64_t arg);     /* 0 / -errno; arg = user VA */
int  fbdev_mmap(uint64_t addr, uint64_t len, uint64_t prot, uint64_t flags,
                uint64_t offset, uint64_t *out_va);
int  fbdev_write(const void *buf, uint64_t len);  /* -EFAULT before mmap     */
int  fbdev_poll(void);
int  fbdev_holders(void);
uint64_t fbdev_mapped_va(void);
uint64_t fbdev_smem_len(void);
/* One-line mode description for the serial log ("1024x768 32bpp pitch=4096"). */
const char *fbdev_mode_text(void);

#endif /* SUTUREOS_FBDEV_H */
