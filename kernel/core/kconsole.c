/* SutureKernel: built-in kernel console ("kernel terminal").
 *
 * This is the default entry point of BOTH build lines: the standalone
 * SutureKernel core image and the full SutureOS distribution boot straight
 * into this console.  It is SutureKernel's own terminal - the screen only
 * shows SutureKernel information, never the distribution name/version and
 * never a "type startgui" hint:
 *
 *   - line editor on the framebuffer terminal (term_*): printable ASCII,
 *     Backspace, Enter, Ctrl+C, Ctrl+L and the prompt "suturekernel# ";
 *   - keyboard input through the core keyboard driver (mbos_kbd_poll/decode,
 *     PS/2 + the injected USB HID path);
 *   - a tiny built-in command set (help/version/uptime/freemem/clear/echo/
 *     reboot/shutdown) implemented purely on kernel services;
 *   - in a SutureOS distribution build (SUTUREOS_DISTRO_BUILD) the same
 *     console also hands every other command line to the distribution shell
 *     (shell_process_line), so `startgui`, file tools and apps keep working.
 *     `startgui` is NOT hard-wired here: the shell decides by inspecting the
 *     image it is running in - a SutureOS image with a GUI runs it, an image
 *     without a GUI reports an error.  In the core image that seam does not
 *     exist at all and distro-only commands are reported as unavailable.
 *
 * It is deliberately separate from kernel/shell (the SutureOS terminal shell
 * and all its userland-facing commands): that whole module stays in the
 * SutureOS distribution and is never linked into libsuturekernel.a.
 */
#include <stitch/types.h>
#include <stitch/console.h>
#include <stitch/io.h>
#include <stitch/string.h>
#include "term.h"
#include "sutureos/kernel_name.h"
#include <sutureos/term_theme.h>

#ifdef SUTUREOS_CORE_PROFILE
#define KC_DISTRO 0
#else
#define KC_DISTRO 1
#endif

#if KC_DISTRO
#include "shell.h"
#endif

/* Set by kmain when this boot came from an installed system volume
 * (/SUTUREOS/INSTALLED): the console then requires a username + password
 * before it shows a prompt.  The live ISO never sets it, so booting the ISO
 * lands straight in a shell for trying the system out, like a live CD. */
static int kc_installed_boot;
void sutureboot_set_installed(int on) { kc_installed_boot = on ? 1 : 0; }
/* v0.77: prompt builder asks whether this boot came from an installed volume. */
int sutureboot_installed(void) { return kc_installed_boot; }

/* v0.77 terminal theme: foreground colour control (arch/x86_64/serial.c).
 * console_set_fg() only affects the framebuffer terminal; serial logs stay
 * plain text so every existing serial assertion keeps matching. */
extern void console_set_fg(uint32_t rgb);

extern int      mbos_kbd_poll(void);
extern int      mbos_kbd_decode(uint8_t scancode);
extern uint64_t moe_pmm_free_count(void);
extern uint64_t time_source_now_ns(void);
extern volatile uint64_t g_tick_count;
extern void power_off(void);
extern void power_reset(void);
extern void usb_hid_idle(void);
extern void usb_xhci_idle(void);

#if KC_DISTRO
/* Distribution build: the SutureOS shell supplies the command dispatcher. */
extern int  shell_process_line(const char *line);
extern void shell_init(void);
extern void shell_refresh_prompt(void);
extern struct shell_state g_shell;   /* only for its prompt string */
#endif

/* ---------- keyboard ring (same policy as the SutureOS terminal input) ---- */
#define KC_RING 64
static char kc_ring[KC_RING];
static int  kc_head, kc_tail;

static void kc_fill(int budget)
{
    while (budget-- > 0) {
        const int sc = mbos_kbd_poll();
        int ch;
        if (sc < 0) return;
        ch = mbos_kbd_decode((uint8_t)sc);
        if (ch <= 0) continue;
        {
            const int next = (kc_head + 1) % KC_RING;
            if (next == kc_tail) return;
            kc_ring[kc_head] = (char)ch;
            kc_head = next;
        }
    }
}

/* Kernel console_getc(): non-blocking char from the keyboard ring. */
int console_getc(void)
{
    kc_fill(16);
    if (kc_tail == kc_head) return -1;
    {
        const char c = kc_ring[kc_tail];
        kc_tail = (kc_tail + 1) % KC_RING;
        return (int)(unsigned char)c;
    }
}

/* ---------- helpers ------------------------------------------------------ */
static void kc_puts(const char *s) { console_puts(s); }

/* Prompt printer: the kernel console owns the prompt line, but after `su` /
 * `login` the distribution shell has refreshed g_shell.prompt to reflect the
 * current identity (root -> "suturekernel# ", user -> "user@suturekernel$ ").
 * The core image has no distribution shell, so it always uses the root form. */
static void kc_prompt(void)
{
    /* v0.77: the prompt is bright green; whatever the user types next is white. */
    console_set_fg(TERM_THEME_PROMPT);
#if KC_DISTRO
    if (g_shell.prompt[0]) {
        kc_puts(g_shell.prompt);
        console_set_fg(TERM_THEME_INPUT);
        return;
    }
#endif
    kc_puts("suturekernel# ");
    console_set_fg(TERM_THEME_INPUT);
}

static int kc_strcmp(const char *a, const char *b)
{
    while (*a && *a == *b) { a++; b++; }
    return (int)(unsigned char)*a - (int)(unsigned char)*b;
}

static void kc_dec(uint64_t v)
{
    char buf[24];
    int n = 0;
    if (v == 0) { console_puts("0"); return; }
    while (v && n < (int)sizeof(buf) - 1) { buf[n++] = (char)('0' + (v % 10)); v /= 10; }
    while (n--) console_putc(buf[n]);
}

static void kc_help(void)
{
    kc_puts("SutureKernel built-in console commands:\n");
    kc_puts("  help       this list\n");
    kc_puts("  version    kernel version and services\n");
    kc_puts("  uptime     time since boot (ms, ns, ticks)\n");
    kc_puts("  freemem    free physical pages\n");
    kc_puts("  clear      clear the terminal\n");
    kc_puts("  echo TEXT  print TEXT\n");
    kc_puts("  reboot     restart the machine\n");
    kc_puts("  shutdown   power off (ACPI S5)\n");
#if KC_DISTRO
    kc_puts("Other commands are handled by the distribution shell of the\n");
    kc_puts("SutureOS image this kernel was built into.\n");
#else
    kc_puts("This console is part of SutureKernel; the SutureOS desktop,\n");
    kc_puts("its shell and userland apps are distribution features.\n");
#endif
}

/* Distribution-only names: in the core image there is no desktop, no
 * SutureOS shell and no userland, so asking for them is an error (like asking
 * a Linux kernel to run a distro command).  In a distribution build these
 * are NOT intercepted here - the distribution shell decides what exists. */
static int kc_distro_only(const char *cmd)
{
    static const char *const names[] = {
        "startgui", "startgui-classic", "startgui-user", "guishell", "guislint",
        "desktop", "ushell", "run", "runbig", "install", "upgrade",
        "ls", "cat", "cd", "pwd", "mkdir", "rm", "cp", "mv", "sync",
        "mount", "umount", "df", "wget", "ping", NULL
    };
    int i;
    for (i = 0; names[i]; i++)
        if (!kc_strcmp(cmd, names[i])) return 1;
    return 0;
}

static int kc_dispatch(const char *line)
{
    const char *orig = line;   /* the full original line, for the distro shell */
    char cmd[KC_RING];
    char arg[KC_RING];
    int n = 0, a = 0;
    while (*line == ' ' || *line == '\t') line++;
    while (*line && *line != ' ' && *line != '\t' && n < (int)sizeof(cmd) - 1)
        cmd[n++] = *line++;
    cmd[n] = '\0';
    while (*line == ' ' || *line == '\t') line++;
    while (*line && a < (int)sizeof(arg) - 1) arg[a++] = *line++;
    arg[a] = '\0';
    if (cmd[0] == '\0') return 0;
    if (!kc_strcmp(cmd, "help") || !kc_strcmp(cmd, "?")) {
        kc_help();
    } else if (!kc_strcmp(cmd, "version")) {
        kc_puts(SUTUREKERNEL_BANNER);
        kc_puts("\nservices: pmm heap console time interrupts scheduler vfs syscalls\n");
    } else if (!kc_strcmp(cmd, "uptime")) {
        kc_puts("tick="); kc_dec(g_tick_count);
        kc_puts(" now_ns="); kc_dec(time_source_now_ns());
        console_putc('\n');
    } else if (!kc_strcmp(cmd, "freemem")) {
        kc_puts("pmm_free_pages="); kc_dec(moe_pmm_free_count());
        console_putc('\n');
    } else if (!kc_strcmp(cmd, "clear")) {
        term_clear_full();
    } else if (!kc_strcmp(cmd, "echo")) {
        console_puts(arg);
        console_putc('\n');
    } else if (!kc_strcmp(cmd, "reboot")) {
        kc_puts("rebooting...\n");
        power_reset();
    } else if (!kc_strcmp(cmd, "shutdown")) {
        kc_puts("powering off...\n");
        power_off();
    }
#if KC_DISTRO
    else {
        /* Everything else belongs to the SutureOS distribution: hand the whole
         * line to its shell.  Whether `startgui` succeeds depends on what this
         * image actually links (the shell checks), never on a hard-coded
         * console answer. */
        {
            int rc = shell_process_line(orig);
            if (rc < 0) {
                console_set_fg(TERM_THEME_ERROR);
                kc_puts("SutureKernel: '"); kc_puts(cmd);
                kc_puts("' failed in the SutureOS userland shell\n");
            }
            return rc;
        }
    }
#else
    else if (kc_distro_only(cmd)) {
        console_set_fg(TERM_THEME_ERROR);
        kc_puts("SutureKernel: '"); kc_puts(cmd); kc_puts("' is not available: ");
        kc_puts("this is the SutureKernel core image (no desktop, no SutureOS shell,\n");
        kc_puts("no userland or in-kernel applications are linked).\n");
        kc_puts("Use a SutureOS distribution image for GUI/desktop/app commands.\n");
        return -1;
    } else {
        console_set_fg(TERM_THEME_ERROR);
        kc_puts("unknown command: "); kc_puts(cmd); kc_puts(" (type 'help')\n");
        return -1;
    }
#endif
    return 0;
}

#if KC_DISTRO
/* v0.77: the desktop terminal (kernel/shell/guiterm.c) runs a command line
 * through the very same dispatcher the kernel console uses: the built-in
 * console commands (help/version/uptime/freemem/echo/clear) plus everything
 * the distribution shell handles. */
int suturekernel_exec_line(const char *line)
{
    return kc_dispatch(line);
}
#endif

/* Login gate for an installed system: ask for the account name and its
 * password the installer recorded, and only then let the console run commands.
 * Passwordless accounts (empty shadow field) are accepted without a prompt, the
 * same rule login/su apply. */
static void kc_login_gate(void)
{
#if !KC_DISTRO
    /* The core image has no installed-volume login gate: it boots straight to
     * the console.  (login.c belongs to the distribution shell and would pull
     * shell_puts/shell_refresh_prompt into the core link.) */
    return;
#else
    extern int login_authenticate(const char *user, const char *password);
    extern int login_switch(const char *user);
    extern int login_read_line(const char *prompt, char *out, size_t outlen,
                               int hidden);
    char user[64];
    char pass[96];
    int tries = 0;

    if (!kc_installed_boot) return;

    for (;;) {
        user[0] = '\0';
        console_set_fg(TERM_THEME_INFO);
        if (login_read_line("SutureKernel login: ", user, sizeof(user), 0) < 0)
            continue;
        if (!user[0]) { console_puts("\n"); continue; }
        if (login_authenticate(user, NULL) == 0) {
            (void)login_switch(user);
            return;
        }
        /* Needs a password: ask for it (never echoed). */
        for (tries = 0; tries < 3; tries++) {
            pass[0] = '\0';
            console_set_fg(TERM_THEME_INFO);
            if (login_read_line("Password: ", pass, sizeof(pass), 1) < 0) break;
            if (login_authenticate(user, pass) == 0) {
                int i;
                for (i = 0; i < (int)sizeof(pass); i++) pass[i] = 0;
                (void)login_switch(user);
                return;
            }
            { int i; for (i = 0; i < (int)sizeof(pass); i++) pass[i] = 0; }
            console_set_fg(TERM_THEME_ERROR);
            console_puts("Login incorrect\n");
        }
        console_puts("\n");
    }
#endif
}


/* ---------- the console loop --------------------------------------------- */
void suturekernel_console(void)
{
    char line[KC_RING];
    int n = 0;

#if KC_DISTRO
    shell_init();
#endif
    /* A blank screen first: the boot log ends above, and the console gets its
     * own clean screen instead of sharing the last line with the log. */
    term_clear_full();

    kc_login_gate();
#if KC_DISTRO
    /* v0.77: the session starts in the identity's home directory, which the
     * prompt shows as ~ (installed system: the logged-in account; live ISO:
     * the default "user"). */
    { extern void shell_enter_home(void); shell_enter_home(); }
#endif

    /* System information above the prompt is bright cyan (the theme's "info"). */
    console_set_fg(TERM_THEME_INFO);
    console_puts("SutureKernel console - type 'help' for commands\n");
    kc_puts(SUTUREKERNEL_BANNER);
    console_puts("\n");
    kc_prompt();

    for (;;) {
        const int c = console_getc();
        if (c < 0) {
            /* No input pending: yield the CPU in a bounded way so the timer,
             * scheduler and USB HID pump can run (same pacing policy as the
             * SutureOS terminal loops: no sched_yield here). */
            usb_hid_idle();
            usb_xhci_idle();
            __asm__ volatile("pause");
            continue;
        }
        if (c == '\r' || c == '\n') {
            console_putc('\n');
            line[n] = '\0';
            /* v0.77: command output is blue; a failing command's message is
             * recoloured red by the shell classifier / the error paths. */
            console_set_fg(TERM_THEME_OUTPUT);
            (void)kc_dispatch(line);
            n = 0;
#if KC_DISTRO
            /* Keep the distribution shell's own prompt in sync (su/login),
             * but the kernel console always shows the kernel prompt. */
            shell_refresh_prompt();
#endif
            kc_prompt();
            continue;
        }
        if (c == 0x03) {                 /* Ctrl+C: abandon the line */
            n = 0;
            console_puts("^C\n");
            kc_prompt();
            continue;
        }
        if (c == 0x0C) {                 /* Ctrl+L: clear + redraw prompt */
            term_clear_full();
            kc_prompt();
            kc_puts(line);
            continue;
        }
        if (c == '\b' || c == 0x7F) {    /* Backspace */
            if (n > 0) {
                n--;
                console_puts("\b \b");
            }
            continue;
        }
        if (c >= 32 && c < 127 && n < KC_RING - 1) {
            line[n++] = (char)c;
            console_putc((char)c);
        }
        /* other control/escape sequences are ignored by the core console */
    }
}
