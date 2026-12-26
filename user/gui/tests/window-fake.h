/* SPDX-License-Identifier: LGPL-3.0-or-later */

#ifndef AUXILIARYOS_GUI_TESTS_WINDOW_FAKE_H
#define AUXILIARYOS_GUI_TESTS_WINDOW_FAKE_H

/*
 * An output for a test to draw on, in place of /kernel/window/N: a window
 * client given window_fake_ops calls it instead of the bus. It answers the
 * calls an application makes for one window, its pixels in a memfd as the
 * kernel's are, counts them, and leaves the rest to the test's hook.
 */

#include<stdbool.h>
#include<stddef.h>
#include<stdint.h>
#include<gui/window-client.h>

#define WINDOW_FAKE_UNHANDLED (-2)
#define WINDOW_FAKE_HELD_EVENTS 64U
#define WINDOW_FAKE_ACCESSIBILITY_NODES WINDOW_ACCESSIBILITY_NODE_MAX
#define WINDOW_FAKE_ACCESSIBILITY_TEXT (WINDOW_ACCESSIBILITY_TEXT_MAX/2U)

typedef struct window_fake window_fake;

enum window_fake_endpoint_property{
	WINDOW_FAKE_ENDPOINT_NONE,
	WINDOW_FAKE_ENDPOINT_INTEGER,
	WINDOW_FAKE_ENDPOINT_ZERO,
	WINDOW_FAKE_ENDPOINT_NEGATIVE,
	WINDOW_FAKE_ENDPOINT_STRING,
};

/*
 * A call the test answers itself, before the fake does: 0, or -1 and errno,
 * an answer written with gui_window_answer_begin when it has one; or
 * WINDOW_FAKE_UNHANDLED to let the fake answer.
 */
typedef int(*window_fake_hook)(
	window_fake*fake,const char*method,ipcbus_view args,gui_window_answer*answer
);
typedef int(*window_fake_wait_hook)(window_fake*fake,int timeout_ms);

struct window_fake{
	gui_window_caps caps;
	gui_window_info info;
	char path[GUI_WINDOW_PATH_MAX];
	char title[WINDOW_TITLE_MAX];
	bool title_before_create;
	bool created;
	/* The window's pixels, shared as its buffer; pixels maps all of it. */
	int buffer_fd;
	uint8_t*pixels;
	size_t pixels_size;
	uint32_t client_id;
	enum window_fake_endpoint_property endpoint_property;
	int64_t endpoint_id;
	char property_path[GUI_WINDOW_PATH_MAX];
	char property_name[32];
	unsigned opens;
	unsigned closes;
	unsigned live_windows;
	unsigned creates;
	unsigned destroys;
	unsigned buffers;
	unsigned maps;
	unsigned unmaps;
	/* Event waits the client asked for, and the timeout of the last one. */
	unsigned waits;
	int wait_timeout_ms;
	unsigned damages;
	unsigned presents;
	unsigned moves;
	unsigned resizes;
	unsigned restacks;
	/* SetSolid calls, and what the last one said. */
	unsigned solids;
	bool solid;
	uint32_t solid_argb;
	unsigned calls;
	gui_rect last_damage;
	bool last_damage_full;
	bool last_present_full;
	gui_eink_output eink;
	bool output_owner;
	uint64_t pending_frame;
	uint64_t pending_cookie;
	uint64_t pending_generation;
	char last_method[32];
	/* fail_method fails fail_count times (or once when zero); the next map can fail with ENOMEM. */
	const char*fail_method;
	int fail_errno;
	unsigned fail_count;
	/* A cross-process owner can reject a cleanup for a token it does not own. */
	int cancel_present_errno;
	bool fail_map;
	/* The id a window gets, and the bytes each row of its buffer has past its pixels. */
	uint32_t create_id;
	uint32_t stride_pad;
	/* The client the fake's events go to, and those kept until one listens. */
	gui_window_client*listener;
	gui_window_client*primary_listener;
	struct window_event held[WINDOW_FAKE_HELD_EVENTS];
	size_t held_count;
	window_fake_hook hook;
	void*hook_opaque;
	window_fake_wait_hook wait_hook;
	/* The accessibility tree the window last published, as the output keeps it. */
	uint32_t accessibility_client;
	bool restrict_accessibility_client;
	struct window_accessibility_node accessibility_nodes[WINDOW_FAKE_ACCESSIBILITY_NODES];
	char accessibility_text[WINDOW_FAKE_ACCESSIBILITY_TEXT];
	size_t accessibility_count;
	size_t accessibility_text_length;
	unsigned accessibility_sets;
	gui_window_ui_probe ui_probe;
};

extern const gui_window_client_ops window_fake_ops;

/* An output of width by height in ARGB8888, with the features an application window uses. */
extern void window_fake_init(window_fake*fake,uint32_t width,uint32_t height);
extern void window_fake_fini(window_fake*fake);
/* The window's geometry as the output has it now, its buffer sized to match. */
extern void window_fake_set_size(window_fake*fake,uint32_t width,uint32_t height);
/* A buffer of at least size bytes before the window has one, for a test to fill. */
extern int window_fake_reserve(window_fake*fake,size_t size);
/* Hands events to the listening client, as the output's channel would. */
extern void window_fake_events(window_fake*fake,const struct window_event*events,size_t count);
/* The published node of role whose name is name, or NULL. */
extern const struct window_accessibility_node*window_fake_accessibility_find(
	const window_fake*fake,const char*name,uint32_t role
);
/* Sends an accessibility action on node as the screen reader's would arrive. */
extern void window_fake_accessibility_action(window_fake*fake,uint64_t node,uint32_t action,int64_t value);
extern void window_fake_accessibility_action_generation(
	window_fake*fake,uint64_t node,uint32_t action,int64_t value,uint64_t generation
);
extern bool window_fake_arg_int(ipcbus_view args,const char*key,int64_t*value);
extern bool window_fake_arg_bool(ipcbus_view args,const char*key,bool*value);
extern const char*window_fake_arg_string(ipcbus_view args,const char*key);
/* The shared memory an argument names, mapped writable into *address; ipcbus_shm_unmap lets it go. */
extern bool window_fake_arg_shm(ipcbus_view args,const char*key,ipcbus_shm_ref*ref,void**address);

#endif
