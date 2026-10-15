/* SPDX-License-Identifier: LGPL-3.0-or-later */
#ifndef KERNEL_DISPLAY_DP_EVENTS_H
#define KERNEL_DISPLAY_DP_EVENTS_H

#include <stdbool.h>
#include <stdint.h>
#include <kernel/core/of.h>

typedef struct display_dp_event_source display_dp_event_source;
typedef struct display_dp_event_subscription display_dp_event_subscription;

typedef enum display_dp_orientation {
	DISPLAY_DP_ORIENTATION_NONE,
	DISPLAY_DP_ORIENTATION_NORMAL,
	DISPLAY_DP_ORIENTATION_REVERSE,
} display_dp_orientation;

typedef struct display_dp_event {
	display_dp_orientation orientation;
	unsigned int lanes;
	bool active;
	bool usb3;
	bool hpd;
	bool irq;
} display_dp_event;

typedef struct display_dp_event_snapshot {
	uint64_t sequence;
	uint64_t link_generation;
	uint64_t irq_sequence;
	display_dp_orientation orientation;
	unsigned int lanes;
	bool available;
	bool active;
	bool usb3;
	bool hpd;
} display_dp_event_snapshot;

/*
 * Notifications run serialized in sleepable producer context. A callback may
 * copy the snapshot and wake a worker, but must not reenter this registry.
 */
typedef void (*display_dp_event_notify)(const struct display_dp_event_snapshot *snapshot,
				      void *private);

extern display_dp_event_source *
display_dp_event_source_register(const of_node *connector);
/* The owner stops publishers first. Subscribers retain the final snapshot. */
extern void display_dp_event_source_unregister(display_dp_event_source *source);
extern int display_dp_event_publish(display_dp_event_source *source,
				    const display_dp_event *event);
/* Registration delivers the current snapshot before returning. */
extern display_dp_event_subscription *
display_dp_events_subscribe(const of_node *connector,
			    display_dp_event_notify notify, void *private);
/* Waits for any callback to finish; private data can be freed afterward. */
extern void
display_dp_events_unsubscribe(display_dp_event_subscription *subscription);

#endif
