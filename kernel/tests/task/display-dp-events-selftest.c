// SPDX-License-Identifier: LGPL-3.0-or-later

#define TAG "dp-events-test"
#include <defines.h>
#include <errno.h>
#include <stdlib.h>
#include <libfdt.h>
#include <kernel/core/log.h>
#include <kernel/task/sync.h>
#include <kernel/tests/selftest.h>
#include <kernel/interaction/display/display-dp-events.h>

static unsigned int passed, failed;

static void check(bool ok, const char *reason)
{
	if (ok)
		passed++;
	else {
		failed++;
		log_error("FAIL: %s", reason);
	}
}

typedef struct event_capture {
	display_dp_event_snapshot snapshot;
	unsigned int calls;
	bool block;
	completion entered;
	completion release;
} event_capture;

static void capture(const display_dp_event_snapshot *snapshot, void *private)
{
	event_capture *state = private;

	state->snapshot = *snapshot;
	state->calls++;
	if (state->block) {
		complete(&state->entered);
		(void)wait_for_completion_timeout(&state->release, 5000);
	}
}

typedef struct event_race {
	display_dp_event_source *source;
	display_dp_event_subscription *subscription;
	display_dp_event event;
	completion started;
	completion done;
} event_race;

static int publish_task(void *argument)
{
	event_race *race = argument;

	return display_dp_event_publish(race->source, &race->event);
}

static int unsubscribe_task(void *argument)
{
	event_race *race = argument;

	complete(&race->started);
	display_dp_events_unsubscribe(race->subscription);
	complete(&race->done);
	return 0;
}

static void join_task(task *worker)
{
	int r;

	do {
		r = task_join(worker, NULL);
	} while (r == EINTR);
	check(!r, "join the event worker before releasing its fixture");
}

static void unsubscribe_race(display_dp_event_source *source,
			     display_dp_event_subscription *subscription,
			     event_capture *capture_state)
{
	event_race race = {
		.source = source,
		.subscription = subscription,
		.event = {
			.orientation = DISPLAY_DP_ORIENTATION_NORMAL,
			.lanes = 4, .active = true, .hpd = true,
		},
	};
	task *publisher, *remover = NULL;

	completion_init(&capture_state->entered, "dp-event-entered");
	completion_init(&capture_state->release, "dp-event-release");
	completion_init(&race.started, "dp-event-remove-started");
	completion_init(&race.done, "dp-event-remove-done");
	capture_state->block = true;
	publisher = task_create_kernel_ex("dp-event-publish", publish_task,
					  &race, TASK_PRIORITY_DEFAULT, false);
	if (!publisher || task_start(publisher)) {
		if (publisher)
			task_free(publisher);
		check(false, "start the event publisher");
		goto release_subscription;
	}
	if (!wait_for_completion_timeout(&capture_state->entered, 1000)) {
		remover = task_create_kernel_ex("dp-event-remove",
						unsubscribe_task, &race,
						TASK_PRIORITY_DEFAULT, false);
		if (remover && task_start(remover)) {
			task_free(remover);
			remover = NULL;
		}
		if (remover) {
			check(!wait_for_completion_timeout(&race.started, 1000),
			      "the remover reaches the subscription boundary");
			check(wait_for_completion_timeout(&race.done, 10) ==
				      ETIMEDOUT,
			      "unsubscribe waits for a running callback");
		} else {
			check(false, "start the subscription remover");
		}
	} else {
		check(false, "the callback reaches its lifetime boundary");
	}
	complete(&capture_state->release);
	join_task(publisher);
	if (remover) {
		join_task(remover);
		return;
	}
release_subscription:
	capture_state->block = false;
	display_dp_events_unsubscribe(subscription);
}

static int dp_events_selftest(void)
{
	char *storage = malloc(4096);
	fdt tree = storage;
	event_capture state = { 0 }, late = { 0 };
	display_dp_event event = {
		.orientation = DISPLAY_DP_ORIENTATION_NORMAL,
		.lanes = 4,
		.active = true,
		.hpd = true,
	};
	display_dp_event_source *source = NULL;
	display_dp_event_subscription *subscription = NULL, *second = NULL;
	of_node connector = {.fdt = &tree, .node = 0};
	uint64_t generation;
	unsigned int calls;

	passed = failed = 0;
	if (!storage || fdt_create_empty_tree(storage, 4096)) {
		free(storage);
		return ENOMEM;
	}
	check(!display_dp_events_subscribe(&connector, capture, &state) &&
		      errno == EPROBE_DEFER,
	      "defer consumers until their provider exists");
	source = display_dp_event_source_register(&connector);
	check(source != NULL, "register a connector event source");
	if (!source)
		goto done;
	check(!display_dp_event_source_register(&connector) && errno == EEXIST,
	      "reject duplicate connector publishers");
	subscription = display_dp_events_subscribe(&connector, capture, &state);
	check(subscription && state.calls == 1 && state.snapshot.available &&
		      !state.snapshot.hpd,
	      "replay a disconnected initial snapshot");
	if (!subscription)
		goto done;
	check(!display_dp_event_publish(source, &event) &&
		      state.snapshot.lanes == 4,
	      "publish a negotiated four-lane DP link");
	generation = state.snapshot.link_generation;
	event.irq = true;
	check(!display_dp_event_publish(source, &event) &&
		      !display_dp_event_publish(source, &event) &&
		      state.snapshot.irq_sequence == 2 &&
		      state.snapshot.link_generation == generation,
	      "retain repeated IRQ edges without changing the link generation");
	event.irq = false;
	event.lanes = 2;
	event.usb3 = true;
	event.orientation = DISPLAY_DP_ORIENTATION_REVERSE;
	check(!display_dp_event_publish(source, &event) &&
		      state.snapshot.usb3 &&
		      state.snapshot.orientation ==
			      DISPLAY_DP_ORIENTATION_REVERSE &&
		      state.snapshot.link_generation == generation + 1,
	      "preserve polarity and USB lane ownership across reconfiguration");
	event.lanes = 4;
	calls = state.calls;
	check(display_dp_event_publish(source, &event) == EINVAL &&
		      state.calls == calls && state.snapshot.lanes == 2,
	      "reject four-lane DP together with USB3 without changing state");
	event.lanes = 2;
	second = display_dp_events_subscribe(&connector, capture, &late);
	check(second && late.snapshot.lanes == 2 &&
		      late.snapshot.irq_sequence == 2,
	      "late consumers receive owned current state and IRQ history");
	event.hpd = false;
	event.irq = true;
	check(display_dp_event_publish(source, &event) == EINVAL,
	      "reject IRQ pulses while HPD is low");
	unsubscribe_race(source, subscription, &state);
	subscription = NULL;
	calls = state.calls;
	display_dp_event_source_unregister(source);
	source = NULL;
	check(state.calls == calls && second && !late.snapshot.available &&
		      !late.snapshot.active && !late.snapshot.hpd,
	      "removal withdraws the link and never calls a detached consumer");
done:
	if (subscription)
		display_dp_events_unsubscribe(subscription);
	if (second)
		display_dp_events_unsubscribe(second);
	if (source)
		display_dp_event_source_unregister(source);
	free(storage);
	log_info("DP events self test done: %u passed, %u failed", passed,
		 failed);
	return failed ? EIO : 0;
}

REGISTER_DRIVER_SELFTEST(dp_events, "dp-events", "DisplayPort event lifetime",
			 dp_events_selftest, SELFTEST_DEFAULT);
