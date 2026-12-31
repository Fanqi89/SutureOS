/* SutureOS: Simple Terminal Shell
 * Minimal terminal emulator with command line editing, history, and builtins
 * Compatible with Linux-like terminal interface (black background, white text)
 */
#ifndef STITCH_SHELL_H
#define STITCH_SHELL_H

#include <stitch/types.h>

/* Shell configuration */
#define SHELL_MAX_CMD_LEN     256
#define SHELL_MAX_ARGS        16
#define SHELL_HISTORY_SIZE    16
#define SHELL_PROMPT_MAX      128

/* Terminal colors (VGA text mode compatible) */
#define TERM_COLOR_BLACK      0x000000
#define TERM_COLOR_WHITE      0xFFFFFF
#define TERM_COLOR_RED        0xFF0000
#define TERM_COLOR_GREEN      0x00FF00
#define TERM_COLOR_YELLOW     0xFFFF00
#define TERM_COLOR_BLUE       0x0000FF
#define TERM_COLOR_MAGENTA    0xFF00FF
#define TERM_COLOR_CYAN       0x00FFFF

/* Shell state */
struct shell_state {
    char cmdline[SHELL_MAX_CMD_LEN];
    int cmdline_len;
    int cursor_pos;
    
    /* History */
    char history[SHELL_HISTORY_SIZE][SHELL_MAX_CMD_LEN];
    int history_count;
    int history_index;
    
    /* Prompt */
    char prompt[SHELL_PROMPT_MAX];
    
    /* Terminal state */
    bool running;
    int exit_code;
    
    /* Colors */
    uint32_t fg_color;
    uint32_t bg_color;
};

/* Initialize shell */
void shell_init(void);

/* Main shell loop - blocks until exit */
int shell_run(void);

/* Process a single line of input */
int shell_process_line(const char *line);

/* Built-in commands */
int shell_cmd_help(int argc, char **argv);
int shell_cmd_clear(int argc, char **argv);
int shell_cmd_log(int argc, char **argv);
int shell_cmd_mouseinfo(int argc, char **argv);
int shell_cmd_echo(int argc, char **argv);
int shell_cmd_exit(int argc, char **argv);
int shell_cmd_reboot(int argc, char **argv);
int shell_cmd_shutdown(int argc, char **argv);
int shell_cmd_startgui(int argc, char **argv);
int shell_cmd_startgui_classic(int argc, char **argv);
int shell_cmd_startgui_user(int argc, char **argv);
int shell_cmd_ls(int argc, char **argv);
int shell_cmd_cd(int argc, char **argv);
int shell_cmd_pwd(int argc, char **argv);
int shell_cmd_cat(int argc, char **argv);
int shell_cmd_write(int argc, char **argv);
int shell_cmd_append(int argc, char **argv);
int shell_cmd_hexdump(int argc, char **argv);
int shell_cmd_wget(int argc, char **argv);
int shell_cmd_wc(int argc, char **argv);
int shell_cmd_head(int argc, char **argv);
int shell_cmd_tail(int argc, char **argv);
int shell_cmd_grep(int argc, char **argv);
int shell_cmd_stat(int argc, char **argv);
int shell_cmd_sync(int argc, char **argv);
int shell_cmd_persist(int argc, char **argv);
int shell_cmd_ps(int argc, char **argv);
int shell_cmd_kill(int argc, char **argv);
int shell_cmd_sudo(int argc, char **argv);
int shell_cmd_login(int argc, char **argv);   /* multiuser: login [user]      */
int shell_cmd_su(int argc, char **argv);
int shell_cmd_whoami(int argc, char **argv);
int shell_cmd_id(int argc, char **argv);
int shell_cmd_passwd(int argc, char **argv);
int shell_cmd_users(int argc, char **argv);   /* multiuser: list accounts     */
int shell_cmd_useradd(int argc, char **argv); /* multiuser: create an account */
int shell_cmd_userdel(int argc, char **argv); /* multiuser: delete an account */
int shell_cmd_sudotest(int argc, char **argv);
int shell_cmd_rm(int argc, char **argv);
int shell_cmd_mkdir(int argc, char **argv);
int shell_cmd_rmdir(int argc, char **argv);
int shell_cmd_touch(int argc, char **argv);
int shell_cmd_cp(int argc, char **argv);
int shell_cmd_mv(int argc, char **argv);
int shell_cmd_date(int argc, char **argv);
int shell_cmd_uname(int argc, char **argv);
int shell_cmd_free(int argc, char **argv);
int shell_cmd_systest(int argc, char **argv);
int shell_cmd_pipetest(int argc, char **argv);
int shell_cmd_rtctest(int argc, char **argv);
int shell_cmd_ring3(int argc, char **argv);
int shell_cmd_ring3test(int argc, char **argv);
int shell_cmd_run(int argc, char **argv);
int shell_cmd_runbig(int argc, char **argv);
int shell_cmd_ushell(int argc, char **argv);
int shell_cmd_mount(int argc, char **argv);
int shell_cmd_install(int argc, char **argv);
int shell_cmd_upgrade(int argc, char **argv);
int shell_cmd_umount(int argc, char **argv);
int shell_cmd_df(int argc, char **argv);
int shell_cmd_cpus(int argc, char **argv);
int shell_cmd_smptest(int argc, char **argv);
int shell_cmd_ping(int argc, char **argv);
int shell_cmd_dhcp(int argc, char **argv);
int shell_cmd_nslookup(int argc, char **argv);
/* DNS A-record lookup: dns <name>. */
int shell_cmd_dns(int argc, char **argv);
int shell_cmd_socktest(int argc, char **argv);
int shell_cmd_netstat(int argc, char **argv);
/* TCP (kernel/net/tcp.c): connect + send + receive + close, all polled. */
int shell_cmd_tcpecho(int argc, char **argv);
int shell_cmd_tcpsend(int argc, char **argv);
int shell_cmd_tcpstat(int argc, char **argv);
int shell_cmd_tcpserve(int argc, char **argv);
int shell_cmd_tcpooo(int argc, char **argv);
int shell_cmd_tcpapi(int argc, char **argv);
int shell_cmd_kbdstat(int argc, char **argv);
/* AC'97 audio (kernel/drivers/ac97.c): play a sine tone through the codec. */
int shell_cmd_beep(int argc, char **argv);
/* Intel HDA (kernel/drivers/hda.c): codec status + acceptance tone. */
int shell_cmd_hdatest(int argc, char **argv);
/* Intel HDA output volume (kernel/drivers/hda.c): 0 = mute, 100 = 0 dB. */
int shell_cmd_hdavol(int argc, char **argv);
/* Generic time-source registry (kernel/time/time_source.c). */
int shell_cmd_timesrc(int argc, char **argv);
/* Real vertical retrace (vblank) probe: VGA 0x3DA bit 3 edge rate measured
 * against the HPET clock, CRTC cross-check, 30 bounded present() waits and the
 * raw edge count over one second (kernel/gui/vsync.c). */
int shell_cmd_vsynctest(int argc, char **argv);
/* VirtIO-GPU 2D display backend (kernel/drivers/virtio_gpu.c): attach the
 * static backing store to scanout 0 and animate it, or stop again.  Nothing
 * runs unless the user asks, so the default boot presentation is untouched. */
int shell_cmd_vga2d(int argc, char **argv);
/* VMware SVGA II 2D display backend (kernel/drivers/vmsvga.c): opt-in only. */
int shell_cmd_vmsvga(int argc, char **argv);
/* USB HID (EHCI boot keyboard/mouse + hot-plug): usbinfo [scan|watch [s]]. */
int shell_cmd_usbinfo(int argc, char **argv);
/* Sound Blaster 16 (ISA) status + tone: sb16test [freq_hz] [ms]. */
int shell_cmd_sb16test(int argc, char **argv);
/* AC'97 output volume: ac97vol [0..100]. */
int shell_cmd_ac97vol(int argc, char **argv);
/* Slint GUI prototype (kernel/gui/slint_bridge.c + rust/suture-gui): draw one
 * static prototype frame with Slint's software renderer into the framebuffer. */
int shell_cmd_guislint(int argc, char **argv);
/* Desktop-shell prototype (v0.41.0): windows + taskbar + start menu on the new
 * renderer. Interactive until ESC. */
int shell_cmd_guishell(int argc, char **argv);
int shell_cmd_wlshow(int argc, char **argv);

/* Terminal output helpers */
void shell_putc(char c);
void shell_puts(const char *s);
/* v0.77: the prompt is user@host:cwd$ (or # for root). host is "suturekernel"
 * for the kernel console; the desktop terminal passes "suture". The directory
 * is shown as ~ while it is the identity's home directory. */
void shell_format_prompt(char *out, size_t cap, const char *host);
void shell_refresh_prompt(void);
/* v0.77: cwd / home helpers shared by the console, `cd`, `su`/`login` and the
 * desktop terminal. */
const char *shell_home_dir(void);
int shell_installed_boot(void);
void shell_set_cwd(const char *path);
void shell_enter_home(void);
/* The kernel console (kernel/core/kconsole.c) owns the prompt line now: the
 * distribution shell only keeps g_shell.prompt in sync for `su`/`login`. */
void shell_set_kernel_prompt(int on);
/* Entry point for the "boot straight into the GUI" boot mode: runs the same
 * startgui path without an interactive kernel console task in between. */
int suturekernel_gui(void);
void shell_printf(const char *fmt, ...);
void shell_set_colors(uint32_t fg, uint32_t bg);
void shell_scroll_message(const char *msg);  /* For boot/shutdown messages */

#endif /* STITCH_SHELL_H */
