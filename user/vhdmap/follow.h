/* SPDX-License-Identifier: LGPL-3.0-or-later */
#ifndef VHDMAP_FOLLOW_H
#define VHDMAP_FOLLOW_H

#include<ipcbus-value.h>
#include<stdbool.h>

enum{
	FOLLOW_VHDX_SCAN,
	FOLLOW_KEY_HANDOFF,
	FOLLOW_NEXT_OS_WRITE,
	FOLLOW_OPTIONS,
};

/* Apply the saved settings and call scan when the VHDX files are to be mapped; returns on failure only. */
extern int follow_run(void(*scan)(void));
/* What one setting means: anything but true is off. */
extern bool follow_value(const ipcbus_value*value);
/* Take the write back where its keys are missing; false if it did. */
extern bool follow_resolve(bool wanted[FOLLOW_OPTIONS]);
#endif
