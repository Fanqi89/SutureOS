/* fbtest — ring-3 acceptance program for /dev/fb0 (W3).
 *
 * docs/kernel-userland-split.md §4.2 / §6:
 *   open /dev/fb0 (single holder) -> FBIOGET_VSCREENINFO / FBIOGET_FSCREENINFO
 *   -> mmap(MAP_SHARED) -> draw a 200x100 red block at (100,100) with a 1 px
 *   white border -> the HOST asserts the pixels via a QEMU screendump.
 *
 * Extra negatives the gate checks from the serial log:
 *   - a second open returns -EBUSY (16)
 *   - write() BEFORE mmap returns -EFAULT (14)
 *   - FBIOBLANK is honestly -ENOSYS (38)
 *   - FBIOPUT_VSCREENINFO accepts the current mode and rejects a different one
 *
 * Why the screen is filled with a unique colour before the block is drawn:
 * the host proves "the mmap really wrote the framebuffer and nothing else" by
 * requiring every pixel outside the block/border to equal that fill colour.
 * Drawing happens AFTER the last console line, and the program then idles, so
 * the terminal cannot scroll/repaint over the pattern while the host is
 * capturing it.
 *
 * The program calls the Linux syscall numbers directly (open=2, close=3,
 * read=0, write=1, mmap=9, ioctl=16) through its own six-argument `syscall`
 * stub: user/lib's mmap() wrapper passes only five registers, so the offset
 * would be whatever is left in r9 - here it must be a real 0.
 */
#include <stdint.h>
#include <stdio.h>
#include <string.h>

#include "vimtu64.h"

/* Linux x86_64 syscall numbers used here (the kernel dispatches the same table) */
#define LX_READ  0
#define LX_WRITE 1
#define LX_OPEN  2
#define LX_CLOSE 3
#define LX_MMAP  9
#define LX_IOCTL 16

/* ring-3 bridges added to int 0x80 for the device ABI:
 * 17 = ioctl(fd, request, arg), 18 = mmap(fd, len, prot). */
#define V64_NR_IOCTL 17
#define V64_NR_MMAP  18

#define O_RDWR     2
#define PROT_READ  1
#define PROT_WRITE 2
#define MAP_SHARED 1

/* Linux fb.h ioctls (the ABI from docs §4.2) */
#define FBIOGET_VSCREENINFO 0x4600
#define FBIOPUT_VSCREENINFO 0x4601
#define FBIOGET_FSCREENINFO 0x4602
#define FBIOBLANK           0x4611

/* Identical layouts to kernel/drivers/fbdev.h (that *is* the ABI). */
struct fb_bitfield { uint32_t offset, length, msb_right; };
struct fb_var_screeninfo {
    uint32_t xres, yres, xres_virtual, yres_virtual, xoffset, yoffset;
    uint32_t bits_per_pixel, grayscale;
    struct fb_bitfield red, green, blue, transp;
    uint32_t nonstd, activate, height, width, accel_flags;
    uint32_t pixclock, left_margin, right_margin, upper_margin, lower_margin;
    uint32_t hsync_len, vsync_len, sync, vmode, rotate, colorspace;
    uint32_t reserved[4];
};
struct fb_fix_screeninfo {
    char     id[16];
    uint64_t smem_start;
    uint32_t smem_len, type, type_aux, visual;
    uint16_t xpanstep, ypanstep, ywrapstep;
    uint32_t line_length;
    uint64_t mmio_start;
    uint32_t mmio_len, accel;
    uint16_t capabilities, reserved[2];
};

/* six-argument syscall stub (rdi,rsi,rdx,r10,r8,r9 per the x86_64 ABI) */
static long lx6(long nr, long a1, long a2, long a3, long a4, long a5, long a6)
{
    long ret;
    register long r10 __asm__("r10") = a4;
    register long r8  __asm__("r8")  = a5;
    register long r9  __asm__("r9")  = a6;
    __asm__ volatile("syscall"
                     : "=a"(ret)
                     : "a"(nr), "D"(a1), "S"(a2), "d"(a3),
                       "r"(r10), "r"(r8), "r"(r9)
                     : "rcx", "r11", "memory");
    return ret;
}

static int  g_ok, g_fail;

static void check(int cond, const char *what, long got)
{
    if (cond) {
        g_ok++;
        printf("[fbtest] ok   %s\n", what);
    } else {
        g_fail++;
        printf("[fbtest] FAIL %s (got %ld)\n", what, got);
    }
}

/* ---- pattern geometry (also recomputed by the host gate) ---- */
#define BLK_X 100
#define BLK_Y 100
#define BLK_W 200
#define BLK_H 100

#define FILL_R 0x1E
#define FILL_G 0x2A
#define FILL_B 0x3C

static uint8_t *g_fb;
static uint32_t g_pitch, g_bpp, g_w, g_h;

static void put_px(int x, int y, uint8_t r, uint8_t g, uint8_t b)
{
    uint8_t *p = g_fb + (uint32_t)y * g_pitch + (uint32_t)x * (g_bpp / 8u);
    if (g_bpp == 32) {
        p[0] = b; p[1] = g; p[2] = r; p[3] = 0;   /* XRGB8888 in memory */
    } else {                                       /* 24bpp */
        p[0] = b; p[1] = g; p[2] = r;
    }
}

static void draw_pattern(void)
{
    int x, y;

    for (y = 0; y < (int)g_h; y++)
        for (x = 0; x < (int)g_w; x++)
            put_px(x, y, FILL_R, FILL_G, FILL_B);

    /* 1 px white border around the block (its own ring, outside the red area) */
    for (x = BLK_X - 1; x <= BLK_X + BLK_W; x++) {
        put_px(x, BLK_Y - 1, 0xFF, 0xFF, 0xFF);
        put_px(x, BLK_Y + BLK_H, 0xFF, 0xFF, 0xFF);
    }
    for (y = BLK_Y - 1; y <= BLK_Y + BLK_H; y++) {
        put_px(BLK_X - 1, y, 0xFF, 0xFF, 0xFF);
        put_px(BLK_X + BLK_W, y, 0xFF, 0xFF, 0xFF);
    }
    /* 200x100 solid red */
    for (y = BLK_Y; y < BLK_Y + BLK_H; y++)
        for (x = BLK_X; x < BLK_X + BLK_W; x++)
            put_px(x, y, 0xFF, 0x00, 0x00);
}

int main(void)
{
    struct fb_var_screeninfo var;
    struct fb_fix_screeninfo fix;
    struct fb_var_screeninfo want;
    long fd, fd2, rc, va = -1;
    char one = 'x';

    printf("[fbtest] /dev/fb0 acceptance (W3)\n");

    fd = lx6(LX_OPEN, (long)(uintptr_t)"/dev/fb0", O_RDWR, 0, 0, 0, 0);
    check(fd >= 400, "open(\"/dev/fb0\") returns a device fd (>= 400)", fd);
    if (fd < 400) {
        printf("[fbtest] RESULT FAIL (cannot open the device)\n");
        return 1;
    }
    printf("[fbtest] fd=%ld\n", fd);

    /* ---- second opener must be refused ---- */
    fd2 = lx6(LX_OPEN, (long)(uintptr_t)"/dev/fb0", O_RDWR, 0, 0, 0, 0);
    check(fd2 == -16, "second open is refused with -EBUSY", fd2);

    /* ---- FBIOGET_VSCREENINFO ---- */
    memset(&var, 0, sizeof(var));
    rc = __v64_int80(V64_NR_IOCTL, fd, FBIOGET_VSCREENINFO,
                     (long)(uintptr_t)&var, 0);
    check(rc == 0, "FBIOGET_VSCREENINFO succeeds", rc);
    check(var.xres > 0 && var.yres > 0 && (var.bits_per_pixel == 24 || var.bits_per_pixel == 32),
          "variant info has a usable mode", (long)var.xres);
    check(var.xres == var.xres_virtual && var.yres == var.yres_virtual &&
          var.xoffset == 0 && var.yoffset == 0,
          "virtual resolution matches the visible one", (long)var.yres_virtual);
    check(var.red.offset != var.blue.offset, "colour bitfields describe an RGB layout",
          (long)var.red.offset);
    printf("[fbtest] var: xres=%u yres=%u bpp=%u red=%u/%u green=%u/%u blue=%u/%u\n",
           var.xres, var.yres, var.bits_per_pixel,
           var.red.offset, var.red.length, var.green.offset, var.green.length,
           var.blue.offset, var.blue.length);

    /* ---- FBIOGET_FSCREENINFO ---- */
    memset(&fix, 0, sizeof(fix));
    rc = __v64_int80(V64_NR_IOCTL, fd, FBIOGET_FSCREENINFO,
                     (long)(uintptr_t)&fix, 0);
    check(rc == 0, "FBIOGET_FSCREENINFO succeeds", rc);
    check(fix.line_length >= var.xres * (var.bits_per_pixel / 8u),
          "line_length covers one row", (long)fix.line_length);
    check(fix.smem_start != 0 && fix.smem_len > 0, "smem_start/smem_len are real",
          (long)fix.smem_len);
    check(fix.visual == 2 /* FB_VISUAL_TRUECOLOR */, "visual is TRUECOLOR", (long)fix.visual);
    printf("[fbtest] fix: id=\"%s\" smem_start=0x%x smem_len=%u line_length=%u visual=%u\n",
           fix.id, (unsigned long long)fix.smem_start, fix.smem_len,
           fix.line_length, fix.visual);

    /* ---- write() before mmap must be -EFAULT (contract) ---- */
    rc = lx6(LX_WRITE, fd, (long)(uintptr_t)&one, 1, 0, 0, 0);
    check(rc == -14, "write() before mmap is -EFAULT", rc);

    /* ---- mmap(MAP_SHARED) ---- */
    va = __v64_int80(V64_NR_MMAP, fd, (long)fix.smem_len,
                     PROT_READ | PROT_WRITE, 0);
    check(va > 0, "mmap(MAP_SHARED, offset 0) returns a user address", va);
    if (va <= 0) {
        printf("[fbtest] RESULT FAIL (no mapping)\n");
        return 1;
    }
    printf("[fbtest] mmap -> 0x%lx (%u bytes)\n", (unsigned long)va, fix.smem_len);

    /* MAP_PRIVATE on the framebuffer must be refused (contract: MAP_SHARED only) */
    rc = lx6(LX_MMAP, 0, 4096, PROT_READ | PROT_WRITE, 2 /* MAP_PRIVATE */, fd, 0);
    check(rc < 0, "mmap(MAP_PRIVATE) is refused", rc);
    /* a length larger than smem_len must be refused too */
    rc = lx6(LX_MMAP, 0, (long)fix.smem_len + 4096, PROT_READ | PROT_WRITE,
             MAP_SHARED, fd, 0);
    check(rc < 0, "mmap(len > smem_len) is refused", rc);

    /* ---- FBIOPUT_VSCREENINFO: same mode ok, different mode -EINVAL ---- */
    want = var;
    rc = __v64_int80(V64_NR_IOCTL, fd, FBIOPUT_VSCREENINFO,
                     (long)(uintptr_t)&want, 0);
    check(rc == 0, "FBIOPUT_VSCREENINFO accepts the current mode", rc);
    want = var;
    want.xres += 8;
    rc = __v64_int80(V64_NR_IOCTL, fd, FBIOPUT_VSCREENINFO,
                     (long)(uintptr_t)&want, 0);
    check(rc == -22, "FBIOPUT_VSCREENINFO rejects a different mode with -EINVAL", rc);

    /* ---- FBIOBLANK is honestly unsupported ---- */
    rc = __v64_int80(V64_NR_IOCTL, fd, FBIOBLANK, 4 /* FB_BLANK_POWERDOWN */, 0);
    check(rc == -38, "FBIOBLANK reports -ENOSYS (no real blank in QEMU)", rc);

    /* an unknown ioctl must be -ENOTTY, not a fake success */
    rc = __v64_int80(V64_NR_IOCTL, fd, 0x1234, 0, 0);
    check(rc == -25, "unknown ioctl is -ENOTTY", rc);

    /* ---- draw: last console line, then pixels only ---- */
    g_fb = (uint8_t *)(uintptr_t)va;
    g_pitch = fix.line_length;
    g_bpp = var.bits_per_pixel;
    g_w = var.xres;
    g_h = var.yres;

    printf("[fbtest] preflight: %d ok, %d fail\n", g_ok, g_fail);
    {
        long t0, t1;
        int spin = 0;
        if (g_fail != 0) {
            printf("[fbtest] RESULT FAIL (preflight)\n");
            (void)lx6(LX_CLOSE, fd, 0, 0, 0, 0, 0);
            return 1;
        }
        /* Everything the host must see is drawn HERE, after the last console
         * line: fill the screen with the marker colour, then the block+border.
         * No console output follows, so the terminal cannot repaint over it. */
        printf("[fbtest] drawing: fill=%02x%02x%02x block=(%d,%d,%dx%d) border=1px white\n",
               FILL_R, FILL_G, FILL_B, BLK_X, BLK_Y, BLK_W, BLK_H);
        draw_pattern();
        /* Idle long enough for the host screendump (~10 s at 100 Hz; the tick
         * source is PIT-based, so this is a bound, not a promise). */
        /* Idle long enough for the host screendump.  V64_NR_TICKS is SYS_TIME
         * (epoch SECONDS), not PIT ticks - so this is a 5 s wait with an
         * iteration cap as the safety net. */
        t0 = __v64_int80(V64_NR_TICKS, 0, 0, 0, 0);
        do {
            t1 = __v64_int80(V64_NR_TICKS, 0, 0, 0, 0);
        } while ((t1 - t0) < 5 && spin++ < 2000000);
        /* The host has captured the framebuffer by now; everything below this
         * point may print again (the shell prompt will redraw its own rows). */
        printf("[fbtest] RESULT PASS (host verifies the pixels by screendump)\n");
        (void)lx6(LX_CLOSE, fd, 0, 0, 0, 0, 0);
    }
    return 0;
}
