/* SPDX-License-Identifier: LGPL-3.0-or-later */

#ifndef AUXILIARYOS_USER_ASSISTIVE_H
#define AUXILIARYOS_USER_ASSISTIVE_H

#include<gui/window-client.h>
#include<stdbool.h>
#include<stddef.h>
#include<stdint.h>
#include<stdio.h>

#ifdef __cplusplus
extern "C"{
#endif

typedef struct assistive_consumer assistive_consumer;
typedef void(*assistive_announce_fn)(void*opaque,const char*line);

#define ASSISTIVE_ACCESSIBILITY_RETRY_LIMIT 8U

struct assistive_consumer{
	gui_window_client client;
	assistive_announce_fn announce;
	void*announce_opaque;
	FILE *focus_trace;
	struct window_accessibility_node*nodes;
	char*text;
	char*announcement;
	size_t node_capacity;
	size_t text_capacity;
	size_t announcement_capacity;
	unsigned output;
	/* The focus last spoken, and a hash of what it said: an update that leaves both is not spoken again. */
	uint32_t spoken_window;
	uint64_t spoken_node;
	uint64_t spoken_hash;
	struct window_event pending_event;
	unsigned pending_event_retries;
	bool claimed;
	bool stop;
	bool pending_event_valid;
};

extern void assistive_consumer_init(assistive_consumer*consumer);
extern int assistive_consumer_set_announce(
	assistive_consumer*consumer,assistive_announce_fn announce,void*opaque
);
extern int assistive_consumer_open(assistive_consumer*consumer,unsigned output);
extern int assistive_consumer_close(assistive_consumer*consumer);
extern int assistive_consumer_claim(assistive_consumer*consumer);
extern int assistive_consumer_release(assistive_consumer*consumer);
extern int assistive_consumer_dump(assistive_consumer*consumer);
extern int assistive_consumer_handle_event(
	assistive_consumer*consumer,const struct window_event*event
);
extern int assistive_consumer_action(
	assistive_consumer*consumer,uint32_t window_id,uint64_t window_generation,
	uint64_t generation,
	uint64_t node_id,gui_accessibility_action action,int64_t value,
	uint64_t cookie
);
extern int assistive_consumer_activate(
	assistive_consumer*consumer,uint32_t window_id,uint64_t window_generation,
	uint64_t generation,
	uint64_t node_id,uint64_t cookie
);
extern int assistive_consumer_poll(assistive_consumer*consumer,int timeout_ms);
extern void assistive_consumer_request_stop(assistive_consumer*consumer);
extern void assistive_announce_stdio(void*opaque,const char*line);

#ifdef __cplusplus
}
#endif

#endif
