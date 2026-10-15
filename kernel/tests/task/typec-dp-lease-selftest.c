// SPDX-License-Identifier: GPL-2.0-only

#define TAG "typec-dp-lease-test"
#include <kernel/tests/selftest.h>
#include "../../drivers/soc/qcom/pmic-glink-altmode/pmic-glink-altmode.h"
#include "../../drivers/usb/typec/core/typec-core.h"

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

typedef struct lease_fixture {
	display_dp_event_snapshot snapshot;
	display_dp_event_source *source;
	display_dp_event_subscription *subscription;
	completion preparing;
	typec_mux_dev mux_device;
	typec_switch_dev switch_device;
	typec_mux mux;
	typec_switch sw;
	pmic_glink_altmode_port port;
	typec_mux_state state;
	typec_displayport_data data;
	typec_orientation orientation;
	typec_orientation hardware_orientation;
	unsigned long hardware_mode;
	unsigned int mutations;
	unsigned int prepares;
	bool acked;
	bool unsafe;
	bool fail_four_lanes;
	int result;
} lease_fixture;

static void mutation(lease_fixture *fixture)
{
	__atomic_fetch_add(&fixture->mutations, 1, __ATOMIC_RELAXED);
	if (!__atomic_load_n(&fixture->acked, __ATOMIC_ACQUIRE))
		__atomic_store_n(&fixture->unsafe, true, __ATOMIC_RELEASE);
}

static unsigned int mutation_count(lease_fixture *fixture)
{
	return __atomic_load_n(&fixture->mutations, __ATOMIC_ACQUIRE);
}

static bool unsafe_mutation(lease_fixture *fixture)
{
	return __atomic_load_n(&fixture->unsafe, __ATOMIC_ACQUIRE);
}

static int fake_mux(typec_mux_dev *mux, const typec_mux_state *state)
{
	lease_fixture *fixture = typec_mux_get_drvdata(mux);

	if (fixture->fail_four_lanes && state->mode == TYPEC_DP_STATE_C)
		return EIO;
	if (fixture->hardware_mode != state->mode) {
		mutation(fixture);
		fixture->hardware_mode = state->mode;
	}
	return 0;
}

static int fake_switch(typec_switch_dev *sw, typec_orientation orientation)
{
	lease_fixture *fixture = typec_switch_get_drvdata(sw);

	if (fixture->hardware_orientation != orientation) {
		mutation(fixture);
		fixture->hardware_orientation = orientation;
	}
	return 0;
}

static void observe(const display_dp_event_snapshot *snapshot, void *private)
{
	lease_fixture *fixture = private;

	fixture->snapshot = *snapshot;
	if (snapshot->preparing) {
		fixture->prepares++;
		complete(&fixture->preparing);
	}
}

static int transition_task(void *argument)
{
	lease_fixture *fixture = argument;

	fixture->result = pmic_altmode_configure_port(
		NULL, &fixture->port, &fixture->state, fixture->orientation, 0);
	return fixture->result;
}

static void join_transition(task *worker)
{
	int r;

	do {
		r = task_join(worker, NULL);
	} while (r == EINTR);
	check(!r, "join the producer before releasing its request");
}

static task *begin_transition(lease_fixture *fixture)
{
	task *worker;

	completion_reinit(&fixture->preparing);
	__atomic_store_n(&fixture->acked, false, __ATOMIC_RELEASE);
	worker = task_create_kernel_ex("typec-dp-transition", transition_task,
				       fixture, TASK_PRIORITY_DEFAULT, false);
	if (!worker || task_start(worker)) {
		if (worker)
			task_free(worker);
		check(false, "start a Type-C producer transaction");
		return NULL;
	}
	if (wait_for_completion_timeout(&fixture->preparing, 1000)) {
		check(false,
		      "the producer requests a drain before programming");
		display_dp_events_unsubscribe(fixture->subscription);
		fixture->subscription = NULL;
		join_transition(worker);
		return NULL;
	}
	return worker;
}

static bool complete_transition(lease_fixture *fixture, int drain_error,
				int expected)
{
	unsigned int before = mutation_count(fixture);
	task *worker = begin_transition(fixture);

	if (!worker)
		return false;
	check(mutation_count(fixture) == before && !fixture->snapshot.active &&
		      !fixture->snapshot.hpd,
	      "prepare withdraws admission without touching the mux");
	__atomic_store_n(&fixture->acked, true, __ATOMIC_RELEASE);
	check(!display_dp_events_ack(fixture->subscription,
				     fixture->snapshot.lease_id, drain_error),
	      "acknowledge the requested drain outside the callback");
	join_transition(worker);
	check(fixture->result == expected,
	      "propagate drain or hardware results");
	if (drain_error)
		check(mutation_count(fixture) == before,
		      "a failed drain leaves hardware untouched");
	check(!unsafe_mutation(fixture),
	      "every routing mutation follows a drain ACK");
	return true;
}

static void fixture_init(lease_fixture *fixture)
{
	completion_init(&fixture->preparing, "typec-dp-preparing");
	mutex_init(&fixture->mux_device.lock, "typec-dp-fake-mux");
	mutex_init(&fixture->switch_device.lock, "typec-dp-fake-switch");
	fixture->mux_device.registered = true;
	fixture->mux_device.set = fake_mux;
	fixture->mux_device.driver_data = fixture;
	fixture->switch_device.registered = true;
	fixture->switch_device.set = fake_switch;
	fixture->switch_device.driver_data = fixture;
	fixture->mux.devices[0] = &fixture->mux_device;
	fixture->mux.count = 1;
	fixture->sw.devices[0] = &fixture->switch_device;
	fixture->sw.count = 1;
	fixture->port.typec_mux = &fixture->mux;
	fixture->port.typec_switch = &fixture->sw;
	fixture->port.dp_events = fixture->source;
	fixture->port.active = true;
	fixture->hardware_mode = TYPEC_STATE_SAFE;
	fixture->orientation = TYPEC_ORIENTATION_REVERSE;
	fixture->data.status = DP_STATUS_ENABLED | DP_STATUS_HPD_STATE;
	fixture->data.conf = DP_CONF_SET_PIN_ASSIGN(BIT(3));
	fixture->state = (typec_mux_state){
		.svid = USB_TYPEC_DP_SID,
		.mode = TYPEC_DP_STATE_D,
		.data = &fixture->data,
	};
}

static int typec_dp_lease_selftest(void)
{
	lease_fixture *fixture = zalloc(sizeof(*fixture));
	fdt tree = malloc(4096);
	of_node connector = { .fdt = &tree, .node = 0 };
	unsigned int prepares, mutations;
	task *worker;

	passed = failed = 0;
	if (!fixture || !tree || fdt_create_empty_tree(tree, 4096)) {
		free(fixture);
		free(tree);
		return ENOMEM;
	}
	fixture->source = display_dp_event_source_register(&connector);
	check(fixture->source != NULL, "register a fake connector provider");
	if (!fixture->source)
		goto done;
	fixture_init(fixture);
	fixture->subscription =
		display_dp_events_subscribe(&connector, observe, fixture);
	check(fixture->subscription != NULL,
	      "register the asynchronous DP consumer");
	if (!fixture->subscription)
		goto done;
	if (!complete_transition(fixture, 0, 0))
		goto done;
	check(fixture->snapshot.active && fixture->snapshot.hpd &&
		      fixture->snapshot.lanes == 2 && fixture->snapshot.usb3 &&
		      !fixture->snapshot.preparing,
	      "commit advertises the applied two-lane role after ACK");
	prepares = fixture->prepares;
	fixture->data.status |= DP_STATUS_IRQ_HPD;
	__atomic_store_n(&fixture->acked, false, __ATOMIC_RELEASE);
	check(!pmic_altmode_configure_port(NULL, &fixture->port,
					   &fixture->state,
					   fixture->orientation, 0) &&
		      fixture->prepares == prepares &&
		      fixture->snapshot.irq_sequence == 1 &&
		      !unsafe_mutation(fixture),
	      "an IRQ on the same role needs no routing transaction");
	fixture->data.status &= ~DP_STATUS_IRQ_HPD;
	fixture->data.conf = DP_CONF_SET_PIN_ASSIGN(BIT(2));
	fixture->state.mode = TYPEC_DP_STATE_C;
	if (!complete_transition(fixture, EIO, EIO))
		goto done;
	check(!fixture->snapshot.active && !fixture->snapshot.preparing,
	      "a rejected drain cannot leave a new active lease");
	fixture->fail_four_lanes = true;
	if (!complete_transition(fixture, 0, EIO))
		goto done;
	check(!fixture->snapshot.active && !fixture->snapshot.preparing &&
		      fixture->hardware_mode == TYPEC_STATE_SAFE,
	      "a hardware failure aborts into an inactive safe role");
	fixture->fail_four_lanes = false;
	if (!complete_transition(fixture, 0, 0))
		goto done;
	check(fixture->snapshot.active && fixture->snapshot.lanes == 4 &&
		      !fixture->snapshot.usb3,
	      "a fresh transaction can retry after an aborted hardware change");
	fixture->state = (typec_mux_state){ .mode = TYPEC_STATE_SAFE };
	fixture->orientation = TYPEC_ORIENTATION_NONE;
	if (!complete_transition(fixture, 0, 0))
		goto done;
	check(!fixture->snapshot.active && !fixture->snapshot.hpd &&
		      fixture->hardware_mode == TYPEC_STATE_SAFE,
	      "disconnect drains before resetting the hardware role");
	fixture->state = (typec_mux_state){
		.svid = USB_TYPEC_DP_SID,
		.mode = TYPEC_DP_STATE_C,
		.data = &fixture->data,
	};
	fixture->orientation = TYPEC_ORIENTATION_NORMAL;
	mutations = mutation_count(fixture);
	worker = begin_transition(fixture);
	if (worker) {
		display_dp_events_unsubscribe(fixture->subscription);
		fixture->subscription = NULL;
		join_transition(worker);
		check(fixture->result == ECANCELED &&
			      mutation_count(fixture) == mutations,
		      "consumer removal cancels a pending transaction before MMIO");
	}
done:
	if (fixture->subscription)
		display_dp_events_unsubscribe(fixture->subscription);
	if (fixture->source)
		display_dp_event_source_unregister(fixture->source);
	free(tree);
	free(fixture);
	log_info("Type-C DP lease self test done: %u passed, %u failed", passed,
		 failed);
	return failed ? EIO : 0;
}

REGISTER_DRIVER_SELFTEST(typec_dp_lease, "typec-dp-lease",
			 "Type-C DP drain and routing transactions",
			 typec_dp_lease_selftest, SELFTEST_DEFAULT);
