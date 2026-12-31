/* StitchOS (缝合怪系统) - early console interface */
#ifndef STITCH_CONSOLE_H
#define STITCH_CONSOLE_H

#include <stitch/types.h>

void console_init(void);              /* bring up COM1 16550 */
void console_putc(char c);
void console_puts(const char *s);
void console_printf(const char *fmt, ...);
/* v0.77 terminal theme: foreground colour (0x00RRGGBB) for console output on
 * the screen. Serial logs stay plain text; 0 restores the terminal default. */
void     console_set_fg(uint32_t rgb);
uint32_t console_get_fg(void);

#endif /* STITCH_CONSOLE_H */
