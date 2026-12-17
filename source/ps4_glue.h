/*
 * ps4_glue.h - what the three PS4 source files share
 *
 *   ps4_mem.c      reads and writes the memory of the running game
 *   ps4_ui.c       menus and questions with the system dialogs
 *   plugin_main.c  plugin entry, controller, pause, files
 *
 * License: MIT
 */
#ifndef PS4_GLUE_H
#define PS4_GLUE_H

#include "cs_core.h"

/* milliseconds since the game started (steady clock) */
uint64_t ps4_now_ms(void);

/* ---- ps4_mem.c ---- */

/*
 * Call once, before the app is created. Gives the engine an allocator whose
 * memory is left out of every search, and reads the memory map of the game.
 * Returns 0 on success.
 */
int ps4_mem_init(void);

const cs_mem_ops *ps4_mem_get_ops(void);

/* false: only normal writable game memory is searched. true: also memory the game cannot write to. */
void ps4_mem_set_scan_all(bool on);

/* Size in bytes of the module that is loaded at base (0 if it cannot be found). */
uint64_t ps4_module_size_at(uint64_t base);

/* ---- ps4_ui.c ---- */

void ps4_ui_set_user(int32_t user_id);

/* Called about every 10 ms while a dialog is on the screen (so frozen values keep being written). */
void ps4_ui_set_idle(void (*fn)(void *), void *arg);

const cs_ui_ops *ps4_ui_get_ops(void);

#endif
