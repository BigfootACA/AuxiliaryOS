/* SPDX-License-Identifier: LGPL-3.0-or-later */

#ifndef AUXILIARYOS_USER_NOTIFICATION_PRIVATE_H
#define AUXILIARYOS_USER_NOTIFICATION_PRIVATE_H

#include"protocol.h"
#include<gui/canvas.h>
#include<gui/font.h>
#include<gui/theme.h>
#include<gui/window-client.h>
#include<poll.h>
#include<stdbool.h>
#include<stddef.h>
#include<stdint.h>
#include<sys/types.h>
#include<sys/window.h>

#define NOTIFICATION_QUEUE_MAX NOTIFICATION_SNAPSHOT_MAX
#define NOTIFICATION_CLIENT_INITIAL_CAPACITY 16U
#define NOTIFICATION_LISTEN_BACKLOG 16U
#define NOTIFICATION_CARD_HEIGHT 108U
#define NOTIFICATION_WINDOW_WIDTH 360U
#define NOTIFICATION_WINDOW_MARGIN 12U
#define NOTIFICATION_WINDOW_GAP 8U
#define NOTIFICATION_CLOSE_SIZE 20U
#define NOTIFICATION_ID_NONE 0U
#define NOTIFICATION_ACCESSIBILITY_NODE_CAPACITY \
	(NOTIFICATION_QUEUE_MAX*(NOTIFICATION_ACTION_MAX+1U)+8U)
#define NOTIFICATION_ACCESSIBILITY_ROOT_ID UINT64_C(1)
#define NOTIFICATION_ACCESSIBILITY_WINDOW_ID UINT64_C(2)
#define NOTIFICATION_ACCESSIBILITY_LIST_ID UINT64_C(3)
#define NOTIFICATION_ACCESSIBILITY_ITEM_BASE UINT64_C(100)
#define NOTIFICATION_ACCESSIBILITY_ACTION_BASE UINT64_C(1000)

typedef struct notification_item notification_item;
typedef struct notification_model notification_model;
typedef struct notification_clock_ops notification_clock_ops;
typedef struct notification_transport_ops notification_transport_ops;
typedef struct notification_connection notification_connection;
typedef struct notification_output notification_output;
typedef struct notification_daemon_config notification_daemon_config;
typedef struct notification_daemon notification_daemon;
typedef struct notification_accessibility notification_accessibility;
typedef struct notification_action_target notification_action_target;
typedef union notification_wire_response notification_wire_response;
typedef enum notification_poll_kind notification_poll_kind;
typedef struct notification_poll_map notification_poll_map;

enum notification_poll_kind{
	NOTIFICATION_POLL_LISTENER,
	NOTIFICATION_POLL_CLIENT,
	NOTIFICATION_POLL_OUTPUT,
};

struct notification_poll_map{
	notification_poll_kind kind;
	size_t index;
};

union notification_wire_response{
	notification_wire_reply reply;
	notification_wire_close close;
	notification_wire_snapshot_header snapshot;
	uint64_t alignment;
	uint8_t bytes[NOTIFICATION_RESPONSE_MAX];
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

struct notification_transport_ops{
	int(*open_server)(void*opaque,const char*path);
	int(*open_client)(void*opaque,const char*path);
	int(*accept)(void*opaque,int fd);
	ssize_t(*read)(void*opaque,int fd,void*buffer,size_t length);
	ssize_t(*write)(void*opaque,int fd,const void*buffer,size_t length);
	int(*close)(void*opaque,int fd);
	int(*wait)(void*opaque,struct pollfd*fds,nfds_t count,int timeout_ms);
	int(*remove)(void*opaque,const char*path);
};

struct notification_connection{
	uint8_t receive[NOTIFICATION_FRAME_MAX];
	notification_wire_response response;
	size_t received;
	size_t expected;
	size_t sent;
	size_t response_size;
	int fd;
	uint32_t watch_id;
	notification_close_reason close_reason;
	uint32_t action_index;
	bool replying;
	bool waiting;
};

struct notification_accessibility{
	gui_accessibility_node nodes[NOTIFICATION_ACCESSIBILITY_NODE_CAPACITY];
	gui_accessibility_tree tree;
	uint64_t focused_id;
	char values[NOTIFICATION_QUEUE_MAX][32];
};

struct notification_action_target{
	notification_daemon*daemon;
	uint32_t id;
	uint32_t index;
};

struct notification_output{
	gui_window_client window;
	gui_canvas canvas;
	gui_rect item_rects[NOTIFICATION_QUEUE_MAX];
	gui_rect close_rects[NOTIFICATION_QUEUE_MAX];
	gui_rect action_rects[NOTIFICATION_QUEUE_MAX][NOTIFICATION_ACTION_MAX];
	uint32_t item_ids[NOTIFICATION_QUEUE_MAX];
	uint32_t default_actions[NOTIFICATION_QUEUE_MAX];
	notification_action_target action_targets[NOTIFICATION_QUEUE_MAX][NOTIFICATION_ACTION_MAX];
	size_t item_count;
	uint64_t cookie;
	uint32_t pressed_id;
	uint32_t pressed_action;
	uint32_t touch_slot;
	notification_accessibility accessibility;
	unsigned index;
	bool active;
	bool touch_active;
	void*lv_window;
	void*lv_list;
};

struct notification_daemon_config{
	const notification_clock_ops*clock;
	void*clock_opaque;
	const notification_transport_ops*transport;
	void*transport_opaque;
	const gui_window_client_ops*window_ops;
	void*window_opaque;
	const char*socket_path;
	unsigned default_output;
};

struct notification_daemon{
	notification_model model;
	notification_connection*clients;
	struct pollfd*poll_fds;
	notification_poll_map*poll_map;
	notification_output**outputs;
	size_t client_capacity;
	size_t poll_capacity;
	size_t output_count;
	size_t output_capacity;
	const notification_clock_ops*clock;
	void*clock_opaque;
	const notification_transport_ops*transport;
	void*transport_opaque;
	const gui_window_client_ops*window_ops;
	void*window_opaque;
	const char*socket_path;
	int listen_fd;
	bool initialized;
	bool running;
	bool dirty;
	bool socket_owned;
};

extern const notification_clock_ops notification_posix_clock;
extern const notification_transport_ops notification_posix_transport;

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

extern int notification_stream_write_all(
	const notification_transport_ops*ops,void*opaque,int fd,
	const void*buffer,size_t length
);
extern int notification_stream_read_all(
	const notification_transport_ops*ops,void*opaque,int fd,
	void*buffer,size_t length
);
extern int notification_client_submit(
	const notification_transport_ops*ops,void*opaque,const char*path,
	const notification_message*message,uint32_t*id
);
extern int notification_client_submit_wait(
	const notification_transport_ops*ops,void*opaque,const char*path,
	const notification_message*message,uint32_t*id,uint32_t*action_index
);
extern int notification_client_list_with_ops(
	const notification_transport_ops*ops,void*opaque,const char*path,
	uint32_t output,notification_summary*items,size_t capacity,size_t*count
);
extern int notification_client_dismiss_with_ops(
	const notification_transport_ops*ops,void*opaque,const char*path,
	uint32_t output,uint32_t id
);
extern int notification_client_activate_with_ops(
	const notification_transport_ops*ops,void*opaque,const char*path,
	uint32_t output,uint32_t id,uint32_t action_index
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
extern int notification_accessibility_build(
	notification_accessibility*accessibility,notification_daemon*daemon,
	notification_output*output
);
extern int notification_accessibility_publish(
	notification_accessibility*accessibility,notification_daemon*daemon,
	notification_output*output
);
extern int notification_accessibility_handle_event(
	notification_accessibility*accessibility,notification_daemon*daemon,
	notification_output*output,const struct window_event*event
);
extern int notification_output_disconnect(
	notification_daemon*daemon,notification_output*output
);
extern int notification_output_handle(
	notification_daemon*daemon,notification_output*output,
	const struct window_event*event
);
extern int notification_output_poll(
	notification_daemon*daemon,notification_output*output
);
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
extern notification_connection*notification_connection_acquire(notification_daemon*daemon);
extern int notification_poll_build(notification_daemon*daemon,size_t*result);
extern int notification_daemon_destroy(notification_daemon*daemon);

#endif
