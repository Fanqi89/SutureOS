/* SutureOS: desktop terminal backend (v0.77). See guiterm.h. */
#include "guiterm.h"

#include <stitch/types.h>
#include <stitch/string.h>
#include <stitch/console.h>
#include <sutureos/term_theme.h>
#include "shell.h"
#include "vfs.h"

extern void console_set_fg(uint32_t rgb);
extern void (*g_console_capture)(char c, uint32_t fg);
extern int suturekernel_exec_line(const char *line);   /* kernel/core/kconsole.c */
extern void log_ring_putc(char c);

#define GT_OUT_MAX  48
#define GT_OUT_COLS 140

static char     g_out[GT_OUT_MAX][GT_OUT_COLS];
static uint32_t g_out_color[GT_OUT_MAX];
static int      g_out_n;
static int      g_active;
static int      g_in_run;
static char     g_cur[GT_OUT_COLS];
static int      g_cur_n;
static uint32_t g_cur_color;

/* Commands the desktop terminal may run. Everything else is refused: the
 * handler runs with interrupts disabled, so blocking (tick/IRQ waits),
 * interactive (console_getc) or desktop-toggling commands would hang or
 * dismantle the session. */
static const char *const g_allowed[] = {
    "ls", "cd", "pwd", "cat", "write", "append", "hexdump", "wc", "head",
    "tail", "grep", "stat", "sync", "persist", "ps", "whoami", "id", "users",
    "date", "uname", "free", "df", "mount", "umount", "cpus", "log",
    "mouseinfo", "echo", "version", "uptime", "freemem",
    "fdpass", "shmtest", "unixtest", "sudotest",
    NULL
};

static char gt_lower(char c)
{
    return (c >= 'A' && c <= 'Z') ? (char)(c - 'A' + 'a') : c;
}

/* first word, lower-cased, up to n-1 chars; returns its length */
static int gt_first_word(const char *line, char *out, int n)
{
    int k = 0;
    while (*line == ' ' || *line == '\t') line++;
    while (*line && *line != ' ' && *line != '\t' && k < n - 1) {
        out[k++] = gt_lower(*line++);
    }
    out[k] = '\0';
    return k;
}

static int gt_is_allowed(const char *cmd)
{
    int i;
    for (i = 0; g_allowed[i] != NULL; i++)
        if (strcmp(cmd, g_allowed[i]) == 0) return 1;
    return 0;
}

/* ---------------- capture sink (called from console_putc) ---------------- */

static void gt_store_line(void)
{
    int n = g_cur_n;
    int i;
    if (n > GT_OUT_COLS - 1) n = GT_OUT_COLS - 1;
    /* do not cut a UTF-8 sequence in half: back off over continuation bytes */
    while (n > 0 && ((unsigned char)g_cur[n] & 0xC0u) == 0x80u) n--;
    if (g_out_n >= GT_OUT_MAX) {
        for (i = 1; i < GT_OUT_MAX; i++) {
            memcpy(g_out[i - 1], g_out[i], GT_OUT_COLS);
            g_out_color[i - 1] = g_out_color[i];
        }
        g_out_n = GT_OUT_MAX - 1;
    }
    memcpy(g_out[g_out_n], g_cur, (size_t)n);
    g_out[g_out_n][n] = '\0';
    g_out_color[g_out_n] = (g_cur_color != 0) ? g_cur_color : TERM_THEME_OUTPUT;
    g_out_n++;
    g_cur_n = 0;
    g_cur_color = 0;
}

static void gt_capture(char c, uint32_t fg)
{
    if (!g_active) return;
    if (c == '\r' || c == '\0') return;
    if (c == '\n') {
        gt_store_line();
        return;
    }
    if (c == '\t') {
        int k;
        for (k = 0; k < 4 && g_cur_n < GT_OUT_COLS - 1; k++) g_cur[g_cur_n++] = ' ';
        return;
    }
    if (g_cur_n < GT_OUT_COLS - 1) {
        g_cur[g_cur_n++] = c;
        if (g_cur_color == 0 && c != ' ') g_cur_color = fg;
    }
}

/* ---------------- public API ---------------- */

void gui_term_reset(void)
{
    g_out_n = 0;
    g_cur_n = 0;
    g_cur_color = 0;
}

int gui_term_out_count(void) { return g_out_n; }

int gui_term_out_get(int idx, char *out, int cap)
{
    int n;
    if (idx < 0 || idx >= g_out_n || out == NULL || cap <= 0) return 0;
    n = (int)strlen(g_out[idx]);
    if (n > cap - 1) n = cap - 1;
    memcpy(out, g_out[idx], (size_t)n);
    out[n] = '\0';
    return (int)g_out_color[idx];
}

int gui_term_prompt(char *out, int cap)
{
    if (out == NULL || cap <= 0) return 0;
    shell_format_prompt(out, (size_t)cap, "suture");
    return (int)strlen(out);
}

static void gt_help(void)
{
    console_puts("Desktop terminal - available commands:\n");
    console_puts("  ls  cd  pwd  cat  write  append  hexdump  wc  head  tail  grep  stat\n");
    console_puts("  sync  persist  ps  whoami  id  users  date  uname  free  df\n");
    console_puts("  mount  umount  cpus  log  mouseinfo  echo  version  uptime  freemem\n");
    console_puts("  clear  - empty the terminal\n");
    console_puts("Network, audio, power, install and account commands (su, login,\n");
    console_puts("passwd, sudo ...) are available in the system console only.\n");
}

int gui_term_run(const char *line)
{
    char cmd[24];
    int rc;
    uint32_t prev_fg;

    if (line == NULL) return -1;
    if (g_in_run) return -1;
    g_in_run = 1;
    gui_term_reset();
    prev_fg = TERM_THEME_OUTPUT;

    gt_first_word(line, cmd, (int)sizeof(cmd));
    g_console_capture = gt_capture;
    g_active = 1;
    console_set_fg(TERM_THEME_OUTPUT);

    if (cmd[0] == '\0') {
        rc = 0;
    } else if (strcmp(cmd, "help") == 0) {
        gt_help();
        rc = 0;
    } else if (strcmp(cmd, "clear") == 0) {
        rc = 0;                       /* the window clears its own scrollback */
    } else if (!gt_is_allowed(cmd)) {
        console_set_fg(TERM_THEME_ERROR);
        console_printf("term: '%s' is not available in the desktop terminal\n", cmd);
        console_puts("term: use the system console for this command\n");
        rc = -1;
    } else {
        rc = suturekernel_exec_line(line);
    }

    if (g_cur_n > 0) gt_store_line();   /* output without a trailing newline */
    g_active = 0;
    g_in_run = 0;
    console_set_fg(prev_fg);
    /* Audit trail on the serial console (not captured: capture is off again). */
    console_printf("[gui-term] exec %s rc=%d lines=%d\n", cmd, (uint64_t)(int64_t)rc,
                   (uint64_t)g_out_n);
    return rc;
}
