/* StitchOS (缝合怪系统) - COM1 16550 UART early console
 * Initialization sequence per the classic 16550 bring-up
 * (divisor latch, 8N1, FIFO on) as seen in several of the
 * source kernels (Phobos kernel/dev/chr/ser.cpp, CoolPotOS
 * arch driver ns16550.c, VimtuOS dbg64 serial path).
 */
#include <stitch/io.h>
#include <stitch/console.h>

#define COM1 0x3F8

#define REG_DATA    (COM1 + 0)
#define REG_IER     (COM1 + 1)
#define REG_FCR     (COM1 + 2)
#define REG_LCR     (COM1 + 3)
#define REG_MCR     (COM1 + 4)
#define REG_LSR     (COM1 + 5)

#define LCR_DLAB    0x80
#define LCR_8N1     0x03
#define FCR_ENABLE  0x01
#define FCR_CLEAR   0x06
#define MCR_DTR_RTS 0x03
#define LSR_THRE    0x20

void console_init(void)
{
    outb(REG_IER, 0x00);                /* no interrupts yet */
    outb(REG_LCR, LCR_DLAB);            /* unlock divisor    */
    outb(REG_DATA, 0x01);               /* divisor 1 -> 115200 */
    outb(REG_IER, 0x00);
    outb(REG_LCR, LCR_8N1);             /* 8 bits, no parity, 1 stop */
    outb(REG_FCR, FCR_ENABLE | FCR_CLEAR);
    outb(REG_MCR, MCR_DTR_RTS);
}

/* Screen enable switch. The GUI turns this off while it owns the framebuffer so
 * that kernel log output (which still goes to COM1) cannot paint over the
 * desktop; the terminal is suspended rather than the logging being disabled. */
static int g_screen_enabled = 1;

/* v0.77 terminal theme: foreground colour of console output on the screen.
 * 0 means "terminal default" (white). The serial log and the log ring never
 * see colour escapes: only the framebuffer terminal is told the colour. */
static uint32_t g_console_fg = 0;

/* Giving the screen back to the terminal (GUI exit) re-applies the colour the
 * console last used, so the prompt/input colours survive a desktop session. */
void console_screen_enable(int on)
{
    extern int term_available(void);
    extern void term_set_fg(uint32_t rgb);
    g_screen_enabled = on ? 1 : 0;
    if (g_screen_enabled && term_available())
        term_set_fg(g_console_fg);
}
int  console_screen_enabled(void) { return g_screen_enabled; }

/* Optional sink for the desktop terminal (kernel/shell/guiterm.c): when set,
 * every character that goes through console_putc() is also delivered with
 * its current colour. NULL in the standalone SutureKernel core profile. */
void (*g_console_capture)(char c, uint32_t fg) = 0;

void console_set_fg(uint32_t rgb)
{
    extern int term_available(void);
    extern void term_set_fg(uint32_t rgb);
    g_console_fg = rgb & 0xFFFFFFu;
    /* While the GUI owns the framebuffer the flanterm context must not be fed
     * anything (it would paint over the desktop); only remember the value. */
    if (g_screen_enabled && term_available())
        term_set_fg(g_console_fg);
}

uint32_t console_get_fg(void) { return g_console_fg; }

/* SutureOS console sink.
 *
 * Every character goes to COM1 (so automated boots always have a complete
 * log) AND to the screen: the framebuffer terminal (flanterm, black background
 * with white text) when it is available, otherwise the simple fbcon text
 * renderer. This is what makes the boot log and the shell visible on screen
 * like a Linux console while still being capturable over the serial line. */
void console_putc(char c)
{
    /* Keep the log first: capture before touching any hardware so a broken or
     * slow screen/UART never loses a line. (Captured before the CR inserted
     * below, otherwise every logged line would end with a stray '\r'.) */
    extern void log_ring_putc(char c);
    log_ring_putc(c);

    /* serial next: never lose a line because of a screen problem */
    if (c == '\n') {
        while (!(inb(REG_LSR) & LSR_THRE))
            ;
        outb(REG_DATA, '\r');
    }
    while (!(inb(REG_LSR) & LSR_THRE))
        ;
    outb(REG_DATA, (uint8_t)c);

    /* desktop terminal sink (before the screen switch: the GUI runs with the
     * framebuffer terminal disabled but still wants to capture command output) */
    if (g_console_capture != NULL)
        g_console_capture(c, g_console_fg);

    /* screen second (skipped entirely while the GUI owns the framebuffer) */
    if (!g_screen_enabled)
        return;

    /* flanterm is fed character by character but flushed once per line (it
     * batches internally and per-character flushes mislay text). */
    extern int term_available(void);
    extern void term_putc(char c);
    extern void term_refresh(void);
    extern void fbcon_putc(char c);
    if (term_available()) {
        term_putc(c);
        if (c == '\n')
            term_refresh();
    } else {
        fbcon_putc(c);
    }

    /* virtio-gpu system framebuffer (only when the firmware had none): a line
     * end is pushed to the scanout immediately, because boot has no idle loop
     * yet; single characters (typing echo, backspace) only mark the frame
     * dirty and the shell idle loop presents them. That keeps the per-character
     * console path free of device commands while still making typed input
     * visible within one idle spin. Both calls are no-ops on a normal boot. */
    {
        extern void virtio_gpu_fb_present(void);
        extern void virtio_gpu_fb_mark_dirty(void);
        if (c == '\n')
            virtio_gpu_fb_present();
        else
            virtio_gpu_fb_mark_dirty();
    }
}

void console_puts(const char *s)
{
    while (*s)
        console_putc(*s++);
}
