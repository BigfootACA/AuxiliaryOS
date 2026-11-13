/* SPDX-License-Identifier: LGPL-3.0-or-later */

#ifndef AUXILIARYOS_GUI_ROTATION_LOCK_H
#define AUXILIARYOS_GUI_ROTATION_LOCK_H

#include<stdbool.h>
#include<stdint.h>

/*
 * The last orientation shown, and whether automatic orientation changes may
 * replace it. While locked, the newest event waits for the user to unlock.
 */
typedef struct gui_rotation_lock{
	uint32_t rotation;
	uint32_t pending_rotation;
	bool pending;
	bool locked;
}gui_rotation_lock;

/* 0, 90, 180 or 270 degrees. */
extern bool gui_rotation_lock_valid(uint32_t rotation);
extern void gui_rotation_lock_init(
	gui_rotation_lock*lock,uint32_t rotation,bool locked
);
/* Enable or disable the lock; true when the lock state changed. */
extern bool gui_rotation_lock_set_locked(gui_rotation_lock*lock,bool locked);
/* True when the event changed the shown rotation; a locked event is kept pending. */
extern bool gui_rotation_lock_event(gui_rotation_lock*lock,uint32_t rotation);

#endif
