/* SPDX-License-Identifier: LGPL-3.0-or-later */

#ifndef AUXILIARYOS_DESKTOP_SAVED_STATE_H
#define AUXILIARYOS_DESKTOP_SAVED_STATE_H

#include<stdbool.h>
#include<stddef.h>
#include<stdint.h>
#include<sys/types.h>

typedef struct desktop_saved_state_slot desktop_saved_state_slot;

typedef struct desktop_saved_state_store{
	int bus;
	int methods[4];
	desktop_saved_state_slot*slots;
	size_t count;
	size_t capacity;
}desktop_saved_state_store;

extern int desktop_saved_state_open(desktop_saved_state_store*store,int bus);
extern void desktop_saved_state_close(desktop_saved_state_store*store);

#endif
