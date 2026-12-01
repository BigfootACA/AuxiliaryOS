/* SPDX-License-Identifier: LGPL-3.0-or-later */

#ifndef AUXILIARYOS_USER_NOTIFICATION_PRIVATE_H
#define AUXILIARYOS_USER_NOTIFICATION_PRIVATE_H

#include"protocol.h"
#include<gui/lvgl-window.h>
#include<gui/window-client.h>
#include<poll.h>
#include<stdbool.h>
#include<stddef.h>
#include<stdint.h>
#include<sys/types.h>
#include<sys/window.h>

#define NOTIFICATION_QUEUE_MAX NOTIFICATION_SNAPSHOT_MAX
#define NOTIFICATION_POLL_INITIAL_CAPACITY 8U
#define NOTIFICATION_WAITER_INITIAL_CAPACITY 4U
#define NOTIFICATION_ERROR "org.auxiliaryos.notifications.Error."
#define NOTIFICATION_CARD_HEIGHT 108U
#define NOTIFICATION_WINDOW_WIDTH 360U
#define NOTIFICATION_WINDOW_MARGIN 12U
#define NOTIFICATION_WINDOW_GAP 8U

typedef struct notification_item notification_item;
typedef struct notification_model notification_model;
typedef struct notification_clock_ops notification_clock_ops;
typedef struct notification_waiter notification_waiter;
typedef struct notification_output notification_output;
typedef struct notification_daemon_config notification_daemon_config;
typedef struct notification_daemon notification_daemon;
typedef struct notification_action_target notification_action_target;
typedef enum notification_poll_kind notification_poll_kind;
typedef struct notification_poll_map notification_poll_map;

enum notification_poll_kind{
	NOTIFICATION_POLL_BUS,
	NOTIFICATION_POLL_OUTPUT,
};

struct notification_poll_map{
	notification_poll_kind kind;
	size_t index;
};

struct notification_item{
	notification_message message;
	uint64_t created_ms;
	uint64_t expires_ms;
	uint64_t sequence;
	uint32_t id;
};

struct notification_model{
	notification_item items[NOTIFICATION_QUEUE_MAX];
	size_t count;
	uint64_t sequence;
	uint32_t next_id;
	uint32_t default_output;
};

struct notification_clock_ops{
	int(*now_ms)(void*opaque,uint64_t*milliseconds);
};

/* A submitter waiting for its notification to close, told on Closed. */
struct notification_waiter{
	uint64_t bus;
	uint32_t id;
	notification_close_reason close_reason;
	uint32_t action_index;
};

struct notification_action_target{
	notification_daemon*daemon;
	uint32_t id;
	uint32_t index;
};

/* One output's stack of cards, an LVGL window that reads itself to the screen reader. */
struct notification_output{
	aux_lv_window*window;
	/* The card's own action, or NOTIFICATION_ACTION_NONE, for each card from the top. */
	uint32_t default_actions[NOTIFICATION_QUEUE_MAX];
	/* What each card's buttons act on, as their click handlers are given it. */
	notification_action_target action_targets[NOTIFICATION_QUEUE_MAX][NOTIFICATION_ACTION_MAX];
	size_t item_count;
	uint64_t cookie;
	unsigned index;
	/* The density the window was made for; px() follows it while this output renders. */
	uint32_t dpi;
	bool active;
	/* The output destroyed the window; it goes once its events are read. */
	bool destroyed;
};

struct notification_daemon_config{
	const notification_clock_ops*clock;
	void*clock_opaque;
	const gui_window_client_ops*window_ops;
	void*window_opaque;
	/* where on the bus to serve, NOTIFICATION_BUS_PATH unless set */
	const char*path;
	unsigned default_output;
};

struct notification_daemon{
	struct notification_portal_action*portal_actions[NOTIFICATION_QUEUE_MAX];
	notification_model model;
	notification_summary snapshot[NOTIFICATION_SNAPSHOT_MAX];
	notification_waiter*waiters;
	struct pollfd*poll_fds;
	notification_poll_map*poll_map;
	notification_output**outputs;
	size_t waiter_count;
	size_t waiter_capacity;
	size_t poll_capacity;
	size_t output_count;
	size_t output_capacity;
	const notification_clock_ops*clock;
	void*clock_opaque;
	const gui_window_client_ops*window_ops;
	void*window_opaque;
	const char*path;
	/* the daemon's own bus, apart from the one its windows' waits serve */
	int bus;
	int changed;
	int closed;
	bool initialized;
	bool running;
	bool dirty;
};

extern const notification_clock_ops notification_posix_clock;

extern int notification_model_init(notification_model*model,uint32_t default_output);
extern size_t notification_model_expire(notification_model*model,uint64_t now_ms);
extern int notification_model_submit(
	notification_model*model,const notification_message*message,
	uint64_t now_ms,uint32_t*id
);
extern int notification_model_dismiss(notification_model*model,uint32_t id);
extern int notification_model_dismiss_output(
	notification_model*model,uint32_t output,uint32_t id
);
extern size_t notification_model_snapshot(
	const notification_model*model,uint32_t output,
	notification_summary*items,size_t capacity
);
extern int notification_model_timeout(
	const notification_model*model,uint64_t now_ms,int*timeout_ms
);
extern bool notification_model_contains(
	const notification_model*model,uint32_t id
);

extern notification_output*notification_output_find(
	notification_daemon*daemon,unsigned index
);
extern notification_output*notification_output_get(
	notification_daemon*daemon,unsigned index
);
extern int notification_output_remove(
	notification_daemon*daemon,notification_output*output
);
extern void notification_output_registry_clear(notification_daemon*daemon);
extern int notification_output_prepare(notification_daemon*daemon,unsigned index);
extern int notification_output_render(notification_daemon*daemon,notification_output*output);
extern int notification_output_disconnect(
	notification_daemon*daemon,notification_output*output
);
extern int notification_output_poll(
	notification_daemon*daemon,notification_output*output
);
/* Events already dispatched wait in the output's queue: polling would not see them. */
extern bool notification_output_pending(const notification_output*output);
extern int notification_outputs_refresh(notification_daemon*daemon);
extern void notification_outputs_destroy(notification_daemon*daemon);

extern int notification_daemon_init(
	notification_daemon*daemon,const notification_daemon_config*config
);
extern int notification_daemon_open(notification_daemon*daemon);
extern int notification_daemon_step(notification_daemon*daemon,int timeout_ms);
extern int notification_daemon_activate(
	notification_daemon*daemon,uint32_t id,uint32_t action_index
);
extern notification_waiter*notification_waiter_add(notification_daemon*daemon);
extern void notification_waiter_remove(notification_daemon*daemon,size_t index);
extern int notification_poll_build(notification_daemon*daemon,size_t*result);
extern int notification_daemon_destroy(notification_daemon*daemon);

#endif
