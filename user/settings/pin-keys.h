/* SPDX-License-Identifier: LGPL-3.0-or-later */
#ifndef SETTINGS_PIN_KEYS_H
#define SETTINGS_PIN_KEYS_H
#include<lvgl.h>

/*
 * Answers the keys of a PIN page described by widget names: each event carries
 * its key as user data. Either every key is answered or none, with errno ENOENT
 * for a key the page lacks.
 */
extern int settings_pin_keys_wire(lv_obj_t*(*find)(void*ctx,const char*name),void*ctx,
	lv_event_cb_t callback);
#endif
