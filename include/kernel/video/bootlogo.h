/* SPDX-License-Identifier: LGPL-3.0-or-later */

#ifndef KERNEL_VIDEO_BOOTLOGO_H
#define KERNEL_VIDEO_BOOTLOGO_H

#include<stdint.h>
#include<stddef.h>
#include<stdbool.h>
#include<kernel/core/log.h>

/* Behind the logo: black, as firmware leaves the screen and as Windows draws its boot logo. */
#define BOOTLOGO_BACKGROUND 0xFF000000U

/* Draws the logo on any display already up; called once, before the first console. */
extern void bootlogo_show_early(void);
/* True unless bootlogo=0: a display that comes up gets the logo, which clears what is around it. */
extern bool bootlogo_wanted(void);
/* The lowest level the screen console prints while the logo is up. */
extern log_level bootlogo_console_level(void);
/*
 * Starts the reveal as the interface starts: the logo slows to rest upright,
 * then moves aside for the wordmark. Returns at once.
 */
extern int bootlogo_reveal(void);
/*
 * Revealed first if it was not, the wordmark fades and the logo moves onto the
 * square side x side at (x,y) on the output, or with side 0 the lockup shrinks
 * away; returns once it has. The interface then draws over it and calls
 * bootlogo_done().
 */
extern int bootlogo_exit(int64_t x,int64_t y,uint32_t side);
/* The interface covers the screen: stop drawing the logo and clear it away. */
extern void bootlogo_done(void);
#ifdef CONFIG_FULL_SELFTEST
/* Exercise the production hand-off after an owned layer first returns EBUSY. */
extern int bootlogo_test_handoff(struct device*dev,unsigned mode);
#endif
/* The size of the screen the logo was last shown on; false if it never was. */
extern bool bootlogo_screen_size(uint32_t*width,uint32_t*height);
/* The logo's square on a width x height screen: returns its side, sets its top-left corner. */
extern uint32_t bootlogo_geometry(uint32_t width,uint32_t height,uint32_t*x,uint32_t*y);
/* Draws the upright logo side pixels square over background into 0xAARRGGBB pixels, stride in pixels. */
extern int bootlogo_render(uint32_t*pixels,uint32_t side,size_t stride,uint32_t background);

#endif
