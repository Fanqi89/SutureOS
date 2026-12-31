/* SutureOS terminal colour theme (0x00RRGGBB).
 *
 * One place for the colours the kernel console, the SutureOS shell and the
 * desktop terminal all paint with:
 *   prompt  - the command prompt (bright green)
 *   input   - what the user types (white)
 *   output  - command output after Enter (blue 0x5B8CFF)
 *   error   - error lines (red)
 *   info    - banner / system information (bright cyan)
 * The desktop terminal draws its own text and uses the same values; keep the
 * Rust constants in rust/suture-gui/src/apps.rs in sync (apps::TM_COL_*).
 */
#ifndef SUTUREOS_TERM_THEME_H
#define SUTUREOS_TERM_THEME_H

#define TERM_THEME_PROMPT 0x33FF66u
#define TERM_THEME_INPUT  0xFFFFFFu
#define TERM_THEME_OUTPUT 0x5B8CFFu
#define TERM_THEME_ERROR  0xFF4D4Fu
#define TERM_THEME_INFO   0x2DE2FFu

#endif /* SUTUREOS_TERM_THEME_H */
