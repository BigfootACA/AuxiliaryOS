/* SPDX-License-Identifier: LGPL-3.0-or-later */

#ifndef AUXILIARYOS_USER_EMULATED_INPUT_H
#define AUXILIARYOS_USER_EMULATED_INPUT_H

#include<stdbool.h>
#include<stddef.h>
#include<stdint.h>

#define EMULATED_INPUT_PATH_MAX 256
#define EMULATED_INPUT_NAME_MAX 128
#define EMULATED_INPUT_FRAME_MAX 8
#define EMULATED_INPUT_BUS_PATH "/kernel/input"
#define EMULATED_INPUT_DEVICE_PREFIX "/kernel/input/"

enum emulated_input_modifier{
	EMULATED_INPUT_CTRL=1U<<0,
	EMULATED_INPUT_SHIFT=1U<<1,
	EMULATED_INPUT_ALT=1U<<2,
	EMULATED_INPUT_SUPER=1U<<3,
};

typedef struct emulated_input_event{
	uint16_t type;
	uint16_t code;
	int32_t value;
}emulated_input_event;

typedef int(*emulated_input_send_fn)(void*opaque,
	const emulated_input_event*events,size_t count);

typedef struct emulated_input_model{
	emulated_input_send_fn send;
	void*opaque;
	uint32_t modifiers;
}emulated_input_model;

typedef struct emulated_input_client{
	int bus;
	int error;
	bool bus_open;
	bool opened;
	char device[EMULATED_INPUT_PATH_MAX];
	char session[EMULATED_INPUT_PATH_MAX];
	char name[EMULATED_INPUT_NAME_MAX];
}emulated_input_client;

extern void emulated_input_model_init(emulated_input_model*model,
	emulated_input_send_fn send,void*opaque);
extern bool emulated_input_model_modifier_active(
	const emulated_input_model*model,uint32_t modifier);
extern int emulated_input_model_set_modifier(emulated_input_model*model,
	uint32_t modifier,bool pressed);
extern int emulated_input_model_press_key(emulated_input_model*model,
	uint16_t code);
extern int emulated_input_model_release_modifiers(emulated_input_model*model);

/* NULL finds a keyboard; a path must name an object under /kernel/input/. */
extern int emulated_input_client_open(emulated_input_client*client,
	const char*device);
extern int emulated_input_client_send(void*opaque,
	const emulated_input_event*events,size_t count);
extern void emulated_input_client_close(emulated_input_client*client);

#endif
