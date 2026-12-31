/* SutureOS: desktop terminal backend (v0.77).
 *
 * The desktop terminal window (rust/suture-gui apps.rs) draws its own prompt
 * and the user's input; the command itself runs in the kernel, where the real
 * shell lives:
 *
 *   gui_term_run(line)     execute one command line through the kernel
 *                          console dispatcher (the same one the black-screen
 *                          console uses) and capture everything it prints
 *   gui_term_out_count()   number of output lines of that command
 *   gui_term_out_get(i,..) one line plus its theme colour
 *   gui_term_prompt(buf,.) the prompt for host "suture"
 *
 * Capture is a hook in console_putc() (g_console_capture, arch/x86_64/
 * serial.c): while a command runs, every character it writes - with the
 * foreground colour the shell classifier chose - lands in a line buffer here.
 * The framebuffer terminal is suspended while the desktop owns the screen, so
 * nothing of this is painted by flanterm.
 *
 * The ring-3 desktop reaches these functions through the int 0x80 GUI bridge
 * (kernel/syscall/int80.c, V64_GUI_TERM_*); the in-kernel runner links them
 * directly.
 *
 * Scope note: the command runs inside the GUI bridge call (an int 0x80
 * handler, interrupts off), so only non-blocking, non-interactive commands are
 * allowed; everything else (network, audio, power, install, su/login, ...) is
 * refused with an error line and points at the system console.
 */
#ifndef STITCH_GUI_TERM_H
#define STITCH_GUI_TERM_H

#define GUI_TERM_LINE_MAX 160

int  gui_term_run(const char *line);
int  gui_term_out_count(void);
int  gui_term_out_get(int idx, char *out, int cap);
int  gui_term_prompt(char *out, int cap);
void gui_term_reset(void);

#endif /* STITCH_GUI_TERM_H */
