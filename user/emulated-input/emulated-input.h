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

typedef struct emulated_input_key_spec{
	const char*label;
	uint16_t code;
}emulated_input_key_spec;

typedef struct emulated_input_modifier_spec{
	const char*label;
	uint32_t modifier;
}emulated_input_modifier_spec;

/* Shared button descriptions used by the native and XML front ends. */
extern const emulated_input_key_spec*emulated_input_key_specs(size_t*count);
extern const emulated_input_modifier_spec*emulated_input_modifier_specs(
	size_t*count
);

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
	/* For a touch client: the virtual device the session drives. */
	char virtual_device[EMULATED_INPUT_PATH_MAX];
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

/* Calls show for each keyboard until it returns true; reading which they are takes root. */
typedef bool(*emulated_input_keyboard_show_fn)(void*opaque,const char*path,
	const char*name);
extern int emulated_input_list_keyboards(int bus,
	emulated_input_keyboard_show_fn show,void*opaque);

/*
 * The keyboard service, for a process in the input-control group that is not
 * root. It has a unit of its own, started by the first call, and no window.
 *
 *   Keyboards          a property: [{device, name}], the keyboards there are
 *   Refresh {}         read them again; it also starts the service
 *   Open {device?}     a keyboard for the calling bus: {device, name}
 *   Hold {}            answered when the keyboard is closed; the caller going
 *                      away with it unanswered closes the keyboard, and no key
 *                      is taken without it
 *   Key {code, pressed}, Tap {code}, Close {}
 *
 * Closing a keyboard, however it comes about, lifts the keys held on it.
 */
#define EMULATED_INPUT_KEYBOARD_PATH "/system/emulated-input/keyboard"
#define EMULATED_INPUT_KEYBOARD_MAX 16U
#define EMULATED_INPUT_KEYBOARD_SESSION_MAX 16U
#define EMULATED_INPUT_KEYBOARD_UID_MAX 4U
#define EMULATED_INPUT_KEYBOARD_HELD_MAX 8U
/* Presses a second one user may make for long, and at once. */
#define EMULATED_INPUT_KEYBOARD_RATE 50U
/* Typing, editing, modifier and volume keys; not power, sleep or SysRq. */
extern bool emulated_input_keyboard_code(int64_t code);
/* Serves path on bus until the process ends; ready, if given, runs once it is up. */
extern int emulated_input_keyboard_serve(const char*path,int bus,void(*ready)(void));

typedef struct emulated_input_keyboard{
	int bus;
	bool opened;
	char service[EMULATED_INPUT_PATH_MAX];
	char device[EMULATED_INPUT_PATH_MAX];
	char name[EMULATED_INPUT_NAME_MAX];
}emulated_input_keyboard;

/* A NULL service is EMULATED_INPUT_KEYBOARD_PATH; a NULL device the first keyboard. */
extern int emulated_input_keyboard_each(const char*service,
	emulated_input_keyboard_show_fn show,void*opaque);
extern int emulated_input_keyboard_open(emulated_input_keyboard*keyboard,
	const char*service,const char*device);
extern int emulated_input_keyboard_key(emulated_input_keyboard*keyboard,
	uint16_t code,bool pressed);
extern int emulated_input_keyboard_tap(emulated_input_keyboard*keyboard,
	uint16_t code);
extern void emulated_input_keyboard_close(emulated_input_keyboard*keyboard);

/*
 * Scripted touch. A gesture is a list of steps that the service turns into
 * Linux multitouch protocol B frames on a touch device; coordinates are in
 * the device's own axis units. The "Gesture" method of the service object
 * is root-only (mode 0700) and is how the command line reaches it.
 */
#define EMULATED_INPUT_GESTURE_PATH "/system/emulated-input"
#define EMULATED_INPUT_GESTURE_METHOD "Gesture"
#define EMULATED_INPUT_FRAME_MS 16U
#define EMULATED_INPUT_TAP_MS 50U
#define EMULATED_INPUT_SWIPE_DEFAULT_MS 300U
#define EMULATED_INPUT_SWIPE_MAX_MS 10000U
#define EMULATED_INPUT_WAIT_MAX_MS 10000U
/* All the waits of one gesture together; a finger is never held longer. */
#define EMULATED_INPUT_GESTURE_MAX_MS 10000U
#define EMULATED_INPUT_VIRTUAL_NAME "emulated-input virtual touchscreen"
/* One down, a wait and a move per frame of the longest swipe, and the up. */
#define EMULATED_INPUT_STEP_MAX 1300U
#define EMULATED_INPUT_SLOT_MAX 32U

enum emulated_input_op{
	EMULATED_INPUT_OP_DOWN,
	EMULATED_INPUT_OP_MOVE,
	EMULATED_INPUT_OP_UP,
	EMULATED_INPUT_OP_WAIT,
};

typedef struct emulated_input_step{
	enum emulated_input_op op;
	unsigned slot;
	int32_t x,y;
	unsigned ms;
}emulated_input_step;

typedef struct emulated_input_touch_caps{
	bool multitouch;
	bool has_slot;
	bool has_tracking_id;
	bool has_touch_key;
	int32_t x_min,x_max,y_min,y_max;
	int32_t slot_max;
	int32_t tracking_max;
}emulated_input_touch_caps;

/* A tap is a down, a short hold and an up; each returns the step count or -1. */
extern int emulated_input_expand_tap(emulated_input_step*steps,size_t capacity,
	int32_t x,int32_t y);
extern int emulated_input_expand_swipe(emulated_input_step*steps,
	size_t capacity,int32_t x1,int32_t y1,int32_t x2,int32_t y2,unsigned ms);
/* "X,Y" and "X1,Y1,X2,Y2[,MS]"; -1 with errno EINVAL on any other text. */
extern int emulated_input_parse_tap(const char*text,int32_t*x,int32_t*y);
extern int emulated_input_parse_swipe(const char*text,int32_t*x1,int32_t*y1,
	int32_t*x2,int32_t*y2,unsigned*ms);
/* What a run remembers between steps: the slot addressed, ids, fingers down. */
typedef struct emulated_input_touch_state{
	unsigned last_slot;
	unsigned next_id;
	uint32_t held;
}emulated_input_touch_state;

#define EMULATED_INPUT_STEP_EVENTS_MAX 8U

extern void emulated_input_touch_state_init(emulated_input_touch_state*state);
/*
 * The events of one step for a device, ending in SYN_REPORT; WAIT has none.
 * Returns the event count, or -1 with EINVAL for a point outside the
 * device's axes or a finger that is not in the state the step expects.
 */
extern int emulated_input_step_events(const emulated_input_touch_caps*caps,
	emulated_input_touch_state*state,const emulated_input_step*step,
	emulated_input_event*events,size_t capacity);
/*
 * Opens a virtual touch device of the session's own, with the ranges of the
 * real one (NULL takes the first touchscreen found), and a session on it.
 */
extern int emulated_input_client_open_touch(emulated_input_client*client,
	const char*device,emulated_input_touch_caps*caps);
/*
 * Plays the steps. alive, if given, is asked before each step and ends the
 * run with ECANCELED when it says no; waits longer than EMULATED_INPUT_WAIT_MAX_MS
 * or together than EMULATED_INPUT_GESTURE_MAX_MS are refused up front.
 */
extern int emulated_input_gesture_run(emulated_input_client*client,
	const emulated_input_touch_caps*caps,const emulated_input_step*steps,
	size_t count,bool(*alive)(void*opaque),void*opaque);
/*
 * Who may ask the service for a gesture: root with the admin role, and the
 * services of the units its unit file lists in this variable, as
 * ipcbus_peer_admin_or_unit says.
 */
#define EMULATED_INPUT_CALLERS_ENV "AUX_GESTURE_CALLERS"
/*
 * Calls show for each device that reports touch; strict wants a real
 * touchscreen (multitouch, or a single touch with BTN_TOUCH), otherwise any
 * device with absolute positions qualifies.
 */
typedef void(*emulated_input_touch_show_fn)(void*opaque,const char*path,
	const char*name,const emulated_input_touch_caps*caps);
extern int emulated_input_list_touch(emulated_input_touch_show_fn show,
	void*opaque,bool strict);

/*
 * The service side: a thread answering Gesture at path on bus, which is the
 * bus esysmgr hands a unit that owns its path; a negative bus makes one.
 */
extern int emulated_input_gesture_server_start(const char*path,int bus);
extern void emulated_input_gesture_server_stop(void);
/* How often the server's thread has run its loop: once at start, then per event. */
extern unsigned emulated_input_gesture_server_wakeups(void);
typedef struct emulated_input_gesture_request{
	/* The service object; NULL for EMULATED_INPUT_GESTURE_PATH. */
	const char*service;
	const char*device;
	bool swipe;
	int32_t x1,y1,x2,y2;
	unsigned ms;
	/* How long to wait for a service that is still starting, in ms. */
	unsigned wait_ms;
}emulated_input_gesture_request;

/*
 * The command line side: asks the running service to tap or swipe. Returns
 * 0, else -1 with errno; message receives the service's explanation, if any.
 */
extern int emulated_input_gesture_call(
	const emulated_input_gesture_request*request,char*message,size_t size);

#endif
