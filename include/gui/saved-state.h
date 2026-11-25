/* SPDX-License-Identifier: LGPL-3.0-or-later */

#ifndef AUXILIARYOS_GUI_SAVED_STATE_H
#define AUXILIARYOS_GUI_SAVED_STATE_H

#include<ipcbus.h>
#include<stdint.h>
#include<stdbool.h>

/* The session coordinator owns this object for the lifetime of a desktop. */
#define GUI_SAVED_STATE_PATH "/desktop/session0"
#define GUI_SAVED_STATE_MAX_APP 128U
#define GUI_SAVED_STATE_MAX_PAYLOAD (32U*1024U)

/*
 * Save a bounded typed map.  expected_revision is a compare-and-swap token;
 * zero starts a new activity.  revision receives the durable session revision.
 */
extern int gui_saved_state_save(
	const char*app,uint64_t task,uint64_t activity,int64_t schema,
	uint64_t expected_revision,const ipcbus_value*state,uint64_t*revision
);

/* A missing or schema-incompatible checkpoint is a successful fresh start. */
extern int gui_saved_state_restore(
	const char*app,uint64_t task,uint64_t activity,int64_t schema,
	ipcbus_value**state,uint64_t*revision,bool*found
);

extern int gui_saved_state_clear(
	const char*app,uint64_t task,uint64_t activity,uint64_t expected_revision
);

#endif
