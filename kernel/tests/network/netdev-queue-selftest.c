// SPDX-License-Identifier: LGPL-3.0-or-later
#define TAG "netdev-queue-test"
#include <errno.h>
#include <stdlib.h>
#include <string.h>
#include <kernel/core/log.h>
#include <kernel/core/irq.h>
#include <kernel/net/netdevice.h>
#include <kernel/soc/cpu.h>
#include <kernel/task/handoff.h>
#include <kernel/task/sync.h>
#include <kernel/tests/selftest.h>
#include <kernel/time/timer.h>

#define QUEUE_TEST_TIMEOUT 1000U
#define QUEUE_TEST_PACKET 64U
#define QUEUE_TEST_RECORDS 16U
#define QUEUE_TEST_BYTES (4U * 1024U * 1024U)

enum queue_action {
	QUEUE_SEND,
	QUEUE_DOWN,
	QUEUE_UNREGISTER,
};

struct queue_fixture;

struct queue_call {
	struct queue_fixture *fixture;
	task *worker;
	completion done;
	enum queue_action action;
	int result;
	uint8_t packet[QUEUE_TEST_PACKET];
};

struct queue_record {
	uint8_t packet[QUEUE_TEST_PACKET];
	uint16_t protocol;
	bool offloaded;
	net_packet_offload offload;
};

struct queue_fixture {
	net_device *dev;
	spinlock lock;
	completion entered;
	completion release;
	completion changed;
	struct queue_call calls[3];
	struct queue_record records[QUEUE_TEST_RECORDS];
	uint64_t attempt_ms[QUEUE_TEST_RECORDS];
	unsigned int count;
	unsigned int attempts;
	unsigned int active;
	unsigned int stops;
	unsigned int retries;
	uint8_t hold_id;
	uint8_t fail_id;
	const void *held_packet;
	int stop_error;
	int retry_error;
	bool wake_retry;
	bool driver_down;
	bool invalid;
};

struct queue_state {
	size_t packets;
	size_t bytes;
	unsigned int active;
	bool running;
	bool registered;
	bool up;
	bool blocked;
	bool stopped;
	bool stop_pending;
	net_device_stats stats;
};

static unsigned int checks, failures;

static bool queue_check(bool condition, const char *message)
{
	checks++;
	if (!condition) {
		failures++;
		log_error("netdev queue: %s", message);
	}
	return condition;
}

static struct queue_state queue_snapshot(net_device *dev)
{
	struct queue_state state;
	uintn_t flags = spinlock_lock_irqsave(&dev->tx_lock);

	spinlock_lock(&dev->lock);
	state = (struct queue_state) {
		.packets = dev->tx_pending_packets,
		.bytes = dev->tx_pending_bytes,
		.active = dev->tx_active,
		.running = dev->tx_queue_running,
		.registered = dev->registered,
		.up = !!(dev->flags & NETDEV_F_UP),
		.blocked = dev->tx_blocked,
		.stopped = dev->tx_stopped,
		.stop_pending = dev->stop_pending,
		.stats = dev->stats,
	};
	spinlock_unlock(&dev->lock);
	spinlock_unlock_irqrestore(&dev->tx_lock, flags);
	return state;
}

static bool queue_wait_idle(struct queue_fixture *fixture)
{
	uint64_t deadline = timer_read_milliseconds() + QUEUE_TEST_TIMEOUT;

	do {
		struct queue_state state = queue_snapshot(fixture->dev);

		if (!state.packets && !state.bytes && !state.running && !state.active)
			return true;
		task_msleep(1);
	} while (timer_read_milliseconds() < deadline);
	return false;
}

static bool queue_wait_records(struct queue_fixture *fixture, unsigned int count)
{
	uint64_t deadline = timer_read_milliseconds() + QUEUE_TEST_TIMEOUT;

	for (;;) {
		uint64_t now;
		uintn_t flags = spinlock_lock_irqsave(&fixture->lock);
		bool ready = fixture->count >= count;

		spinlock_unlock_irqrestore(&fixture->lock, flags);
		if (ready)
			return true;
		now = timer_read_milliseconds();
		if (now >= deadline)
			return false;
		if (wait_for_completion_timeout(&fixture->changed, deadline - now))
			return false;
	}
}

static bool queue_wait_blocked(struct queue_fixture *fixture)
{
	uint64_t deadline = timer_read_milliseconds() + QUEUE_TEST_TIMEOUT;

	do {
		if (queue_snapshot(fixture->dev).blocked)
			return true;
		task_msleep(1);
	} while (timer_read_milliseconds() < deadline);
	return false;
}

static int queue_test_open(net_device *dev)
{
	struct queue_fixture *fixture = netdev_priv(dev);
	uintn_t flags = spinlock_lock_irqsave(&fixture->lock);

	fixture->driver_down = false;
	spinlock_unlock_irqrestore(&fixture->lock, flags);
	return 0;
}

static int queue_test_stop(net_device *dev)
{
	struct queue_fixture *fixture = netdev_priv(dev);
	uintn_t flags = spinlock_lock_irqsave(&fixture->lock);
	int error = fixture->stop_error;

	fixture->invalid |= fixture->active != 0;
	fixture->driver_down = true;
	fixture->stops++;
	spinlock_unlock_irqrestore(&fixture->lock, flags);
	return error;
}

static int queue_test_output(net_device *dev, uint16_t protocol,
			     const void *packet, size_t length,
			     const net_packet_offload *offload)
{
	struct queue_fixture *fixture = netdev_priv(dev);
	const uint8_t *bytes = packet;
	bool hold, wake = false;
	uintn_t flags;
	int error = 0;

	flags = spinlock_lock_irqsave(&fixture->lock);
	if (fixture->attempts < QUEUE_TEST_RECORDS)
		fixture->attempt_ms[fixture->attempts] = timer_read_milliseconds();
	else
		fixture->invalid = true;
	fixture->attempts++;
	fixture->active++;
	fixture->invalid |= fixture->active != 1 || fixture->driver_down;
	hold = length && bytes[0] == fixture->hold_id;
	if (hold && !fixture->held_packet)
		fixture->held_packet = packet;
	if (fixture->retries) {
		fixture->retries--;
		error = fixture->retry_error;
	}
	if (fixture->wake_retry) {
		fixture->wake_retry = false;
		wake = true;
		error = EAGAIN;
	}
	spinlock_unlock_irqrestore(&fixture->lock, flags);
	if (hold) {
		complete_all(&fixture->entered);
		if (wait_for_completion_timeout(&fixture->release, QUEUE_TEST_TIMEOUT * 2))
			error = ETIMEDOUT;
	}
	if (wake) {
		(void)netdev_tx_stop(dev);
		(void)netdev_tx_wake(dev);
	}
	flags = spinlock_lock_irqsave(&fixture->lock);
	if (!length || length != QUEUE_TEST_PACKET) {
		fixture->invalid = true;
		error = EINVAL;
	} else if (bytes[0] == fixture->fail_id) {
		error = EIO;
	} else if (!error) {
		if (fixture->count == QUEUE_TEST_RECORDS) {
			fixture->invalid = true;
			error = ENOSPC;
		} else {
			struct queue_record *record = &fixture->records[fixture->count++];

			memcpy(record->packet, packet, length);
			record->protocol = protocol;
			record->offloaded = offload != NULL;
			if (offload)
				record->offload = *offload;
		}
	}
	fixture->active--;
	spinlock_unlock_irqrestore(&fixture->lock, flags);
	complete(&fixture->changed);
	return error;
}

static int queue_test_xmit(net_device *dev, const void *packet, size_t length)
{
	return queue_test_output(dev, 0, packet, length, NULL);
}

static int queue_test_protocol(net_device *dev, uint16_t protocol,
			       const void *packet, size_t length)
{
	return queue_test_output(dev, protocol, packet, length, NULL);
}

static int queue_test_offload(net_device *dev, const void *packet, size_t length,
			      const net_packet_offload *offload)
{
	return queue_test_output(dev, 0, packet, length, offload);
}

static const net_device_ops queue_test_ops = {
	.open = queue_test_open,
	.stop = queue_test_stop,
	.start_xmit = queue_test_xmit,
	.start_xmit_protocol = queue_test_protocol,
	.start_xmit_offload = queue_test_offload,
};

static int queue_call_worker(void *argument)
{
	struct queue_call *call = argument;
	net_device *dev = call->fixture->dev;

	if (call->action == QUEUE_SEND)
		call->result = netdev_queue_xmit(dev, call->packet, sizeof(call->packet));
	else if (call->action == QUEUE_DOWN)
		call->result = netdev_set_up(dev, false);
	else
		call->result = netdev_unregister(dev);
	complete_all(&call->done);
	return 0;
}

static bool queue_start_call(struct queue_fixture *fixture, unsigned int index,
			     enum queue_action action, uint8_t id)
{
	struct queue_call *call = &fixture->calls[index];

	call->fixture = fixture;
	call->action = action;
	memset(call->packet, id, sizeof(call->packet));
	call->worker = task_create_kernel_ex("netdev-queue-call", queue_call_worker,
					     call, TASK_PRIORITY_DEFAULT, false);
	if (!call->worker)
		return false;
	if (task_start(call->worker)) {
		task_free(call->worker);
		call->worker = NULL;
		return false;
	}
	return true;
}

static bool queue_finish_call(struct queue_call *call)
{
	int code = -1;

	if (!call->worker)
		return true;
	if (wait_for_completion_timeout(&call->done, QUEUE_TEST_TIMEOUT))
		return false;
	if (task_join(call->worker, &code))
		return false;
	call->worker = NULL;
	return code == 0;
}

static struct queue_fixture *queue_create(unsigned int length)
{
	net_device *dev = netdev_alloc(sizeof(struct queue_fixture), "txqt%d",
				       &queue_test_ops);
	struct queue_fixture *fixture;

	if (!queue_check(dev != NULL, "allocate an isolated transmit device"))
		return NULL;
	fixture = netdev_priv(dev);
	fixture->dev = dev;
	fixture->retry_error = EAGAIN;
	spinlock_init(&fixture->lock);
	completion_init(&fixture->entered, "queue-test-entered");
	completion_init(&fixture->release, "queue-test-release");
	completion_init(&fixture->changed, "queue-test-changed");
	for (unsigned int i = 0; i < ARRAYLEN(fixture->calls); i++)
		completion_init(&fixture->calls[i].done, "queue-test-call");
	dev->tx_queue_len = length;
	dev->features = dev->hw_features = NETDEV_FEATURE_TX_CHECKSUM;
	if (!queue_check(!netdev_register(dev), "register the transmit fixture")) {
		netdev_put(dev);
		return NULL;
	}
	if (!queue_check(!netdev_set_up(dev, true), "open the transmit fixture")) {
		(void)netdev_unregister(dev);
		netdev_put(dev);
		return NULL;
	}
	return fixture;
}

static void queue_cleanup(struct queue_fixture *fixture)
{
	uintn_t flags = spinlock_lock_irqsave(&fixture->lock);

	fixture->hold_id = 0;
	fixture->retries = 0;
	fixture->retry_error = 0;
	fixture->wake_retry = false;
	fixture->stop_error = 0;
	spinlock_unlock_irqrestore(&fixture->lock, flags);
	complete_all(&fixture->release);
	for (unsigned int i = 0; i < 2; i++) {
		if (!queue_check(queue_finish_call(&fixture->calls[i]),
				 "drain callers before releasing their fixture"))
			return;
	}
	if (queue_snapshot(fixture->dev).registered) {
		if (!queue_check(queue_start_call(fixture, 2, QUEUE_UNREGISTER, 0),
				 "start bounded fixture teardown"))
			return;
		if (!queue_check(queue_finish_call(&fixture->calls[2]),
				 "complete fixture teardown before freeing storage"))
			return;
		if (!queue_check(!fixture->calls[2].result,
				 "unregister the transmit fixture"))
			return;
	}
	if (!queue_check(queue_wait_idle(fixture), "release all queued ownership"))
		return;
	netdev_put(fixture->dev);
}

static bool queue_records_match(struct queue_fixture *fixture,
				const uint8_t *ids, unsigned int count)
{
	uintn_t flags = spinlock_lock_irqsave(&fixture->lock);
	bool valid = !fixture->invalid && fixture->count == count;

	for (unsigned int i = 0; valid && i < count; i++) {
		for (unsigned int j = 0; j < QUEUE_TEST_PACKET; j++) {
			if (fixture->records[i].packet[j] != ids[i]) {
				valid = false;
				break;
			}
		}
	}
	spinlock_unlock_irqrestore(&fixture->lock, flags);
	return valid;
}

static void queue_fifo_case(void)
{
	struct queue_fixture *fixture = queue_create(4);
	uint8_t packets[5][QUEUE_TEST_PACKET];
	struct queue_state state;

	if (!fixture)
		return;
	fixture->hold_id = 1;
	for (unsigned int i = 0; i < ARRAYLEN(packets); i++)
		memset(packets[i], i + 1, sizeof(packets[i]));
	queue_check(!netdev_tx_stop(fixture->dev) &&
		    netdev_xmit(fixture->dev, packets[0], sizeof(packets[0])) == EAGAIN,
		    "preserve direct transmit backpressure while stopped");
	queue_check(!netdev_queue_xmit(fixture->dev, packets[0], sizeof(packets[0])) &&
		    !netdev_queue_xmit(fixture->dev, packets[1], sizeof(packets[1])),
		    "accept copied packets while the hardware queue is stopped");
	memset(packets[0], 0xa5, sizeof(packets[0]));
	memset(packets[1], 0xa5, sizeof(packets[1]));
	(void)netdev_tx_wake(fixture->dev);
	if (!queue_check(!wait_for_completion_timeout(&fixture->entered,
						     QUEUE_TEST_TIMEOUT),
			 "claim the FIFO head in an independent transmit callback"))
		goto done;
	queue_check(!netdev_queue_xmit(fixture->dev, packets[2], sizeof(packets[2])) &&
		    !netdev_queue_xmit(fixture->dev, packets[3], sizeof(packets[3])),
		    "append new producers behind an active FIFO head");
	state = queue_snapshot(fixture->dev);
	queue_check(state.packets == 4 && state.bytes >= 4 * QUEUE_TEST_PACKET &&
		    netdev_queue_xmit(fixture->dev, packets[4], sizeof(packets[4])) == EAGAIN,
		    "retain claimed ownership in the queue capacity limit");
	queue_check(!netdev_set_tx_queue_len(fixture->dev, 2) &&
		    queue_snapshot(fixture->dev).packets == 4 &&
		    netdev_queue_xmit(fixture->dev, packets[4], sizeof(packets[4])) == EAGAIN,
		    "shrinking capacity preserves accepted packets and rejects new ones");
	memset(packets[2], 0xa5, sizeof(packets[2]));
	memset(packets[3], 0xa5, sizeof(packets[3]));
	complete_all(&fixture->release);
	queue_check(queue_wait_records(fixture, 4) && queue_wait_idle(fixture) &&
		    queue_records_match(fixture, (uint8_t[]) { 1, 2, 3, 4 }, 4),
		    "deliver copied payloads once in FIFO order after a wake");
	queue_check(!netdev_queue_xmit(fixture->dev, packets[4], sizeof(packets[4])) &&
		    queue_records_match(fixture, (uint8_t[]) { 1, 2, 3, 4, 5 }, 5),
		    "restore the synchronous fast path after backlog drains");
done:
	queue_cleanup(fixture);
}

static void queue_retry_case(bool early_wake)
{
	struct queue_fixture *fixture = queue_create(4);
	uint8_t packet[QUEUE_TEST_PACKET];
	unsigned int attempts;
	uintn_t flags;
	bool spaced = true;

	if (!fixture)
		return;
	fixture->retry_error = EAGAIN;
	fixture->retries = early_wake ? 0 : 3;
	fixture->wake_retry = early_wake;
	memset(packet, 9, sizeof(packet));
	queue_check(!netdev_queue_xmit(fixture->dev, packet, sizeof(packet)),
		    "retain a packet after a transient driver refusal");
	memset(packet, 0xa5, sizeof(packet));
	queue_check(queue_wait_records(fixture, 1) && queue_wait_idle(fixture) &&
		    queue_records_match(fixture, (uint8_t[]) { 9 }, 1),
		    early_wake ? "survive a wake before retry waiting begins" :
		    "retry EAGAIN without a stop flag or an external wake");
	flags = spinlock_lock_irqsave(&fixture->lock);
	attempts = fixture->attempts;
	for (unsigned int i = 1; i < MIN(attempts, QUEUE_TEST_RECORDS); i++)
		spaced &= fixture->attempt_ms[i] > fixture->attempt_ms[i - 1];
	spinlock_unlock_irqrestore(&fixture->lock, flags);
	queue_check(attempts == (early_wake ? 2U : 4U) &&
		    !queue_snapshot(fixture->dev).stopped,
		    "retry only refused attempts without duplicating acceptance");
	if (!early_wake)
		queue_check(spaced, "wait at least one millisecond between unwoken retries");
	queue_cleanup(fixture);
}

static void queue_retry_status_case(int error, bool queued)
{
	struct queue_fixture *fixture = queue_create(4);
	uint8_t packet[QUEUE_TEST_PACKET];
	struct queue_state state;

	if (!fixture)
		return;
	fixture->retry_error = error;
	fixture->retries = 1;
	memset(packet, 11, sizeof(packet));
	if (queued)
		queue_check(!netdev_tx_stop(fixture->dev) &&
			    !netdev_queue_xmit(fixture->dev, packet, sizeof(packet)) &&
			    !netdev_tx_wake(fixture->dev),
			    "start transient output behind a stopped driver");
	else
		queue_check(!netdev_queue_xmit(fixture->dev, packet, sizeof(packet)),
			    "accept transient output on the fast path");
	queue_check(queue_wait_records(fixture, 1) && queue_wait_idle(fixture) &&
		    queue_records_match(fixture, (uint8_t[]) { 11 }, 1),
		    "retry ENOMEM and EBUSY instead of consuming the frame");
	state = queue_snapshot(fixture->dev);
	queue_check(!state.stats.tx_dropped && state.stats.tx_packets == 1,
		    "account a recovered transient refusal without a drop");
	queue_cleanup(fixture);
}

static void queue_disabled_case(void)
{
	struct queue_fixture *fixture = queue_create(0);
	uint8_t packet[QUEUE_TEST_PACKET];
	struct queue_state state;
	int result;

	if (!fixture)
		return;
	memset(packet, 6, sizeof(packet));
	result = netdev_queue_xmit(fixture->dev, packet, sizeof(packet));
	state = queue_snapshot(fixture->dev);
	queue_check(!result && !state.packets && !state.bytes && !state.running &&
		    queue_records_match(fixture, (uint8_t[]) { 6 }, 1),
		    "zero queue length preserves synchronous direct output");
	(void)netdev_tx_stop(fixture->dev);
	memset(packet, 7, sizeof(packet));
	result = netdev_queue_xmit(fixture->dev, packet, sizeof(packet));
	state = queue_snapshot(fixture->dev);
	queue_check(result == EAGAIN && state.stopped && !state.packets &&
		    !state.bytes && !state.running,
		    "zero queue length refuses stopped output without retaining a copy");
	memset(packet, 0xa5, sizeof(packet));
	queue_check(!netdev_tx_wake(fixture->dev) && queue_wait_idle(fixture) &&
		    queue_records_match(fixture, (uint8_t[]) { 6 }, 1),
		    "a wake never transmits an unaccepted packet");
	fixture->fail_id = 8;
	memset(packet, 8, sizeof(packet));
	result = netdev_queue_xmit(fixture->dev, packet, sizeof(packet));
	state = queue_snapshot(fixture->dev);
	queue_check(result == EIO && !state.packets && !state.bytes &&
		    state.stats.tx_errors == 1 && !state.stats.tx_dropped,
		    "zero queue length propagates permanent direct output errors");
	queue_cleanup(fixture);
}

static void queue_error_case(void)
{
	struct queue_fixture *fixture = queue_create(4);
	uint8_t packet[QUEUE_TEST_PACKET];
	struct queue_state state;

	if (!fixture)
		return;
	fixture->fail_id = 7;
	(void)netdev_tx_stop(fixture->dev);
	memset(packet, 7, sizeof(packet));
	queue_check(!netdev_queue_xmit(fixture->dev, packet, sizeof(packet)),
		    "accept a packet before its permanent driver error is known");
	memset(packet, 8, sizeof(packet));
	queue_check(!netdev_queue_xmit(fixture->dev, packet, sizeof(packet)),
		    "queue traffic behind a failing head");
	(void)netdev_tx_wake(fixture->dev);
	queue_check(queue_wait_records(fixture, 1) && queue_wait_idle(fixture) &&
		    queue_records_match(fixture, (uint8_t[]) { 8 }, 1),
		    "continue with the next packet after a permanent output error");
	state = queue_snapshot(fixture->dev);
	queue_check(state.stats.tx_errors == 1 && state.stats.tx_dropped == 1 &&
		    state.stats.tx_packets == 1 &&
		    state.stats.tx_bytes == sizeof(packet),
		    "account permanent failure and successful output exactly once");
	memset(packet, 7, sizeof(packet));
	queue_check(netdev_xmit(fixture->dev, packet, sizeof(packet)) == EIO,
		    "preserve synchronous permanent errors on the direct API");
	queue_check(!netdev_queue_xmit(fixture->dev, packet, sizeof(packet)) &&
		    queue_snapshot(fixture->dev).stats.tx_errors == 3 &&
		    queue_snapshot(fixture->dev).stats.tx_dropped == 2,
		    "account a permanent error on an idle queued transmit path");
	queue_cleanup(fixture);
}

static void queue_metadata_case(void)
{
	struct queue_fixture *fixture = queue_create(4);
	net_packet_offload offload = {
		.checksum_state = NETDEV_CHECKSUM_PARTIAL,
		.checksum_start = 14,
		.checksum_offset = 6,
	};
	uint8_t packet[QUEUE_TEST_PACKET];
	uintn_t flags;
	bool valid;

	if (!fixture)
		return;
	(void)netdev_tx_stop(fixture->dev);
	memset(packet, 11, sizeof(packet));
	queue_check(!netdev_queue_xmit_protocol(fixture->dev, 0x86dd, packet,
					       sizeof(packet)),
		    "accept protocol-aware deferred output");
	memset(packet, 12, sizeof(packet));
	queue_check(!netdev_queue_xmit_offload(fixture->dev, packet, sizeof(packet),
					      &offload),
		    "accept deferred checksum metadata");
	memset(packet, 0xa5, sizeof(packet));
	memset(&offload, 0xa5, sizeof(offload));
	(void)netdev_tx_wake(fixture->dev);
	queue_check(queue_wait_records(fixture, 2) && queue_wait_idle(fixture) &&
		    queue_records_match(fixture, (uint8_t[]) { 11, 12 }, 2),
		    "copy both deferred output variants");
	flags = spinlock_lock_irqsave(&fixture->lock);
	valid = fixture->records[0].protocol == 0x86dd &&
		fixture->records[1].offloaded &&
		fixture->records[1].offload.checksum_state == NETDEV_CHECKSUM_PARTIAL &&
		fixture->records[1].offload.checksum_start == 14 &&
		fixture->records[1].offload.checksum_offset == 6;
	spinlock_unlock_irqrestore(&fixture->lock, flags);
	queue_check(valid, "preserve protocol and offload metadata after caller reuse");
	queue_cleanup(fixture);
}

static void queue_config_case(void)
{
	static const uint8_t addresses[2][6] = {
		{ 0x02, 0, 0, 0, 0, 1 }, { 0x02, 0, 0, 0, 0, 2 },
	};
	static const uint8_t expected[] = { 21, 22, 31, 32, 33 };
	struct queue_fixture *fixture = queue_create(4);
	net_packet_offload offload = {
		.checksum_state = NETDEV_CHECKSUM_PARTIAL,
		.checksum_start = 14,
		.checksum_offset = 6,
	};
	uint8_t packets[2][QUEUE_TEST_PACKET];
	struct queue_state state;
	net_device_info info = { 0 };
	int result;

	if (!fixture)
		return;
	memset(packets[0], 21, sizeof(packets[0]));
	memset(packets[1], 22, sizeof(packets[1]));
	queue_check(!netdev_set_address(fixture->dev, addresses[0], sizeof(addresses[0])) &&
		    !netdev_tx_stop(fixture->dev) &&
		    !netdev_queue_xmit(fixture->dev, packets[0], sizeof(packets[0])) &&
		    !netdev_queue_xmit(fixture->dev, packets[1], sizeof(packets[1])),
		    "retain stopped traffic before interface configuration");
	queue_check(!netdev_set_flags(fixture->dev, NETDEV_F_PROMISC, NETDEV_F_PROMISC) &&
		    !netdev_set_mtu(fixture->dev, NETDEV_DEFAULT_MTU) &&
		    !netdev_set_features(fixture->dev, NETDEV_FEATURE_TX_CHECKSUM) &&
		    !netdev_set_address(fixture->dev, addresses[0], sizeof(addresses[0])),
		    "apply RX flags and unchanged output configuration");
	state = queue_snapshot(fixture->dev);
	queue_check(state.packets == 2 && state.stopped && !state.stats.tx_dropped &&
		    !netdev_get_info(fixture->dev, &info) && (info.flags & NETDEV_F_PROMISC),
		    "preserve accepted traffic across RX-only and no-op updates");
	queue_check(!netdev_tx_wake(fixture->dev) && queue_wait_records(fixture, 2) &&
		    queue_wait_idle(fixture) && queue_records_match(fixture, expected, 2),
		    "deliver the preserved FIFO after configuration completes");
	for (unsigned int change = 0; change < 3; change++) {
		bool configured;

		memset(packets[0], 23 + change, sizeof(packets[0]));
		queue_check(!netdev_set_features(fixture->dev, NETDEV_FEATURE_TX_CHECKSUM) &&
			    !netdev_tx_stop(fixture->dev) &&
			    !netdev_queue_xmit_offload(fixture->dev, packets[0],
						 sizeof(packets[0]), &offload),
			    "queue old checksum metadata before an output configuration change");
		if (change == 0)
			result = netdev_set_mtu(fixture->dev, NETDEV_DEFAULT_MTU - 100);
		else if (change == 1)
			result = netdev_set_features(fixture->dev, 0);
		else
			result = netdev_set_address(fixture->dev, addresses[1],
					    sizeof(addresses[1]));
		configured = !netdev_get_info(fixture->dev, &info);
		if (change == 0)
			configured &= info.mtu == NETDEV_DEFAULT_MTU - 100;
		else if (change == 1)
			configured &= !info.features;
		else
			configured &= info.addr_len == sizeof(addresses[1]) &&
				!memcmp(info.dev_addr, addresses[1], sizeof(addresses[1]));
		queue_check(!result && configured, "change the active output configuration");
		state = queue_snapshot(fixture->dev);
		queue_check(!state.packets && !state.bytes && state.stopped &&
			    state.stats.tx_dropped == change + 1,
			    "purge old packets and metadata before changing output resources");
		queue_check(!netdev_tx_wake(fixture->dev) && queue_wait_idle(fixture) &&
			    queue_records_match(fixture, expected, 2 + change),
			    "a configuration wake never transmits purged packets");
		memset(packets[1], 31 + change, sizeof(packets[1]));
		queue_check(!netdev_queue_xmit(fixture->dev, packets[1], sizeof(packets[1])) &&
			    queue_records_match(fixture, expected, 3 + change),
			    "accept fresh output after MTU, feature and address changes");
	}
	queue_cleanup(fixture);
}

static void queue_lifecycle_case(bool unregister, bool fail_stop)
{
	struct queue_fixture *fixture = queue_create(4);
	uint8_t packet[QUEUE_TEST_PACKET];
	struct queue_state state;
	uintn_t flags;
	unsigned int stops;
	int result;

	if (!fixture)
		return;
	fixture->hold_id = 1;
	fixture->stop_error = fail_stop ? EIO : 0;
	if (!queue_check(queue_start_call(fixture, 0, QUEUE_SEND, 1),
			 "start an active producer before lifecycle teardown"))
		goto done;
	if (!queue_check(!wait_for_completion_timeout(&fixture->entered,
						     QUEUE_TEST_TIMEOUT),
			 "suspend the active driver callback"))
		goto done;
	memset(packet, 2, sizeof(packet));
	queue_check(!netdev_queue_xmit(fixture->dev, packet, sizeof(packet)),
		    "retain backlog behind the active lifecycle callback");
	if (!queue_check(queue_start_call(fixture, 1,
					 unregister ? QUEUE_UNREGISTER : QUEUE_DOWN, 0),
			 "start lifecycle teardown in an independent task"))
		goto done;
	if (!queue_check(queue_wait_blocked(fixture), "close producer admission"))
		goto done;
	flags = spinlock_lock_irqsave(&fixture->lock);
	stops = fixture->stops;
	spinlock_unlock_irqrestore(&fixture->lock, flags);
	queue_check(!stops &&
		    wait_for_completion_timeout(&fixture->calls[1].done, 10) == ETIMEDOUT,
		    "wait for the active callback before invoking driver stop");
	memset(packet, 3, sizeof(packet));
	result = netdev_queue_xmit(fixture->dev, packet, sizeof(packet));
	queue_check(result == EBUSY || result == ENETDOWN,
		    "reject new producers after lifecycle admission closes");
	complete_all(&fixture->release);
	if (!queue_check(queue_finish_call(&fixture->calls[0]) &&
			 queue_finish_call(&fixture->calls[1]),
			 "finish the producer and its lifecycle waiter"))
		goto done;
	state = queue_snapshot(fixture->dev);
	queue_check(!fixture->calls[0].result &&
		    fixture->calls[1].result == (fail_stop ? EIO : 0) &&
		    !state.up && !state.packets && !state.bytes && !state.active &&
		    !state.running && state.registered == (!unregister || fail_stop) &&
		    state.stop_pending == fail_stop &&
		    queue_records_match(fixture, (uint8_t[]) { 1 }, 1),
		    "purge backlog after active output without replay or stale ownership");
	if (!unregister || fail_stop) {
		flags = spinlock_lock_irqsave(&fixture->lock);
		fixture->hold_id = 0;
		fixture->stop_error = 0;
		spinlock_unlock_irqrestore(&fixture->lock, flags);
		queue_check(netdev_queue_xmit(fixture->dev, packet, sizeof(packet)) == ENETDOWN,
			    "keep stopped and failed-stop devices administratively down");
		queue_check(!netdev_set_up(fixture->dev, true),
			    "reopen only after any pending stop succeeds");
		memset(packet, 4, sizeof(packet));
		queue_check(!netdev_queue_xmit(fixture->dev, packet, sizeof(packet)) &&
			    queue_records_match(fixture, (uint8_t[]) { 1, 4 }, 2),
			    "reopen without transmitting purged packets");
	} else {
		queue_check(netdev_queue_xmit(fixture->dev, packet, sizeof(packet)) == ENODEV,
			    "reject output after successful unregister");
	}
done:
	queue_cleanup(fixture);
}

static bool queue_borrowed_active(struct queue_fixture *fixture)
{
	uintn_t flags = spinlock_lock_irqsave(&fixture->lock);
	bool borrowed = !fixture->invalid && fixture->active == 1 &&
		fixture->attempts == 1 && !fixture->count &&
		fixture->held_packet == fixture->calls[0].packet;

	spinlock_unlock_irqrestore(&fixture->lock, flags);
	return borrowed;
}

static void queue_borrowed_fifo_case(void)
{
	struct queue_fixture *fixture = queue_create(4);
	uint8_t packet[QUEUE_TEST_PACKET];
	struct queue_state state;
	uintn_t flags;
	unsigned int attempts;

	if (!fixture)
		return;
	fixture->hold_id = 1;
	fixture->retries = 1;
	if (!queue_check(queue_start_call(fixture, 0, QUEUE_SEND, 1),
			 "start a borrowed idle frame before a concurrent producer"))
		goto done;
	if (!queue_check(!wait_for_completion_timeout(&fixture->entered,
						     QUEUE_TEST_TIMEOUT),
			 "suspend the borrowed frame before its first EAGAIN"))
		goto done;
	state = queue_snapshot(fixture->dev);
	queue_check(queue_borrowed_active(fixture) && state.packets == 1 &&
		    state.running && state.active == 2,
		    "borrow the caller buffer while retaining its outer activity and capacity");
	memset(packet, 2, sizeof(packet));
	queue_check(!netdev_queue_xmit(fixture->dev, packet, sizeof(packet)) &&
		    queue_snapshot(fixture->dev).packets == 2,
		    "append a copied producer behind the borrowed reservation");
	memset(packet, 0xa5, sizeof(packet));
	queue_check(!netdev_tx_stop(fixture->dev),
		    "stop hardware before the borrowed frame becomes a copied retry");
	complete_all(&fixture->release);
	if (!queue_check(queue_finish_call(&fixture->calls[0]) &&
			 !fixture->calls[0].result,
			 "accept the refused borrowed frame as a stopped FIFO head"))
		goto done;
	memset(fixture->calls[0].packet, 0xa5, sizeof(fixture->calls[0].packet));
	state = queue_snapshot(fixture->dev);
	queue_check(state.packets == 2 && state.bytes >= 2 * QUEUE_TEST_PACKET &&
		    state.stopped && !state.running && !state.active &&
		    queue_records_match(fixture, NULL, 0),
		    "retain both copied packets after releasing the caller buffer");
	queue_check(!netdev_tx_wake(fixture->dev) && queue_wait_records(fixture, 2) &&
		    queue_wait_idle(fixture) &&
		    queue_records_match(fixture, (uint8_t[]) { 1, 2 }, 2),
		    "send the copied retry before its concurrent follower without corruption");
	flags = spinlock_lock_irqsave(&fixture->lock);
	attempts = fixture->attempts;
	spinlock_unlock_irqrestore(&fixture->lock, flags);
	state = queue_snapshot(fixture->dev);
	queue_check(attempts == 3 && state.stats.tx_packets == 2 &&
		    state.stats.tx_bytes == 2 * QUEUE_TEST_PACKET &&
		    !state.stats.tx_errors && !state.stats.tx_dropped &&
		    !state.packets && !state.bytes && !state.running && !state.active,
		    "release borrowed retry ownership and count only the two successful frames");
done:
	queue_cleanup(fixture);
}

static void queue_borrowed_lifecycle_case(bool unregister)
{
	struct queue_fixture *fixture = queue_create(4);
	uint8_t packet[QUEUE_TEST_PACKET];
	struct queue_state state;
	uintn_t flags;
	unsigned int stops;

	if (!fixture)
		return;
	fixture->hold_id = 1;
	fixture->retries = 1;
	if (!queue_check(queue_start_call(fixture, 0, QUEUE_SEND, 1),
			 "start a borrowed frame before lifecycle teardown"))
		goto done;
	if (!queue_check(!wait_for_completion_timeout(&fixture->entered,
						     QUEUE_TEST_TIMEOUT),
			 "hold the first borrowed output refusal during teardown"))
		goto done;
	queue_check(queue_borrowed_active(fixture),
		    "exercise teardown with a live borrowed caller buffer");
	memset(packet, 2, sizeof(packet));
	queue_check(!netdev_queue_xmit(fixture->dev, packet, sizeof(packet)) &&
		    queue_snapshot(fixture->dev).packets == 2,
		    "queue a follower behind the borrowed frame before teardown");
	if (!queue_check(queue_start_call(fixture, 1,
					 unregister ? QUEUE_UNREGISTER : QUEUE_DOWN, 0),
			 "start teardown while the borrowed output callback is held"))
		goto done;
	if (!queue_check(queue_wait_blocked(fixture),
			 "close admission before releasing the borrowed callback"))
		goto done;
	flags = spinlock_lock_irqsave(&fixture->lock);
	stops = fixture->stops;
	spinlock_unlock_irqrestore(&fixture->lock, flags);
	state = queue_snapshot(fixture->dev);
	queue_check(!stops && state.running && state.active == 2 &&
		    wait_for_completion_timeout(&fixture->calls[1].done, 10) == ETIMEDOUT,
		    "wait for both outer admission and driver activity before stopping");
	complete_all(&fixture->release);
	if (!queue_check(queue_finish_call(&fixture->calls[0]) &&
			 queue_finish_call(&fixture->calls[1]),
			 "finish the refused borrowed frame and lifecycle waiter"))
		goto done;
	memset(fixture->calls[0].packet, 0xa5, sizeof(fixture->calls[0].packet));
	state = queue_snapshot(fixture->dev);
	queue_check(fixture->calls[0].result == EBUSY && !fixture->calls[1].result &&
		    !state.up && state.registered == !unregister && !state.stop_pending &&
		    !state.packets && !state.bytes && !state.running && !state.active &&
		    state.stats.tx_dropped == 1 && !state.stats.tx_packets &&
		    !state.stats.tx_bytes && !state.stats.tx_errors &&
		    queue_records_match(fixture, NULL, 0),
		    "reject the borrowed frame without ownership and purge only its accepted follower");
	if (unregister) {
		queue_check(netdev_queue_xmit(fixture->dev, packet, sizeof(packet)) == ENODEV &&
			    queue_records_match(fixture, NULL, 0),
			    "never replay either frame after unregister");
	} else {
		queue_check(!netdev_set_up(fixture->dev, true) && queue_wait_idle(fixture) &&
			    queue_records_match(fixture, NULL, 0),
			    "reopen without replaying the unaccepted or purged frame");
		memset(packet, 3, sizeof(packet));
		queue_check(!netdev_queue_xmit(fixture->dev, packet, sizeof(packet)) &&
			    queue_records_match(fixture, (uint8_t[]) { 3 }, 1),
			    "accept fresh traffic after borrowed-frame teardown");
	}
done:
	queue_cleanup(fixture);
}

static void queue_byte_limit_case(void)
{
	struct queue_fixture *fixture = queue_create(64);
	const size_t length = QUEUE_TEST_BYTES / 16;
	uint8_t *packet;
	struct queue_state state;
	unsigned int accepted = 0;
	int result = 0;

	if (!fixture)
		return;
	packet = malloc(length);
	if (!queue_check(packet != NULL, "allocate a byte-limit producer buffer"))
		goto done;
	memset(packet, 1, length);
	(void)netdev_tx_stop(fixture->dev);
	for (unsigned int i = 0; i < 17; i++) {
		result = netdev_queue_xmit(fixture->dev, packet, length);
		if (result)
			break;
		accepted++;
	}
	state = queue_snapshot(fixture->dev);
	queue_check(result == EAGAIN && accepted && accepted < 16 &&
		    state.packets == accepted && state.bytes <= QUEUE_TEST_BYTES &&
		    state.bytes >= accepted * length,
		    "bound total queued allocations independently of packet capacity");
	free(packet);
done:
	queue_cleanup(fixture);
}

#if defined(__aarch64__)
#define REGISTRY_TEST_SGI 14U

struct registry_irq_test {
	net_device *dev;
	unsigned int hits, errors;
	bool stop;
};

static bool registry_irq(unsigned int irq, void *argument)
{
	struct registry_irq_test *test = argument;
	net_device *dev = netdev_get(test->dev);

	(void)irq;
	if (irq_enabled() || dev != test->dev)
		__atomic_add_fetch(&test->errors, 1, __ATOMIC_RELAXED);
	if (dev) {
		if (netdev_tx_wake(dev))
			__atomic_add_fetch(&test->errors, 1, __ATOMIC_RELAXED);
		netdev_put(dev);
	}
	__atomic_add_fetch(&test->hits, 1, __ATOMIC_RELEASE);
	return true;
}

static int registry_irq_sender(void *argument)
{
	struct registry_irq_test *test = argument;

	while (!__atomic_load_n(&test->stop, __ATOMIC_ACQUIRE)) {
		if (irq_send_ipi(REGISTRY_TEST_SGI, 1))
			__atomic_add_fetch(&test->errors, 1, __ATOMIC_RELAXED);
		task_msleep(1);
	}
	return 0;
}
#endif

static int netdev_registry_selftest(void)
{
#if defined(__aarch64__)
	struct registry_irq_test *test = NULL;
	struct queue_fixture *fixture = NULL;
	net_device_info info[2];
	irq_data *data = irq_get_data(REGISTRY_TEST_SGI);
	irq_stat stat;
	task *sender = NULL;
	uint64_t deadline;
	unsigned int cursor = 0, reads = 0, hits = 0;
	int binding, join_error = 0, r = 0;
	bool masked, registered = false, started = false, drained = true;

	checks = failures = 0;
	if (!cpus_virt_map[1] || cpus_virt_map[1]->status != CPU_RUNNING ||
	    !data || data->hwirq != REGISTRY_TEST_SGI ||
	    !(data->flags & IRQ_DATA_PER_CPU))
		goto skip;
	while (irq_stat_next(&cursor, &stat))
		if (stat.irq == REGISTRY_TEST_SGI)
			goto skip;
	if (task_get_cpu_binding(task_current(), &binding) ||
	    task_bind_cpu(task_current(), 0))
		return EBUSY;
	task_yield();
	if (irq_get_irqchip_state(REGISTRY_TEST_SGI, IRQCHIP_STATE_MASKED, &masked) || !masked) {
		r = ENOTSUP;
		goto out;
	}
	fixture = queue_create(4);
	if (!fixture)
		goto out;
	test = zalloc(sizeof(*test));
	if (!test) {
		r = ENOMEM;
		goto out;
	}
	test->dev = fixture->dev;
	r = irq_register(REGISTRY_TEST_SGI, registry_irq, test, "netdev-registry-test");
	if (!queue_check(!r, "register a free SGI for completion reference acquisition"))
		goto out;
	registered = true;
	irq_enable(REGISTRY_TEST_SGI);
	sender = task_create_kernel_ex("netdev-registry-ipi", registry_irq_sender, test,
				       TASK_PRIORITY_DEFAULT, false);
	if (!queue_check(sender && !task_bind_cpu(sender, 1) && !task_start(sender),
			 "send completion interrupts from another CPU"))
		goto out;
	started = true;
	deadline = timer_read_milliseconds() + 500;
	do {
		net_device *dev = netdev_get_by_name(test->dev->name);

		if (dev != test->dev || netdev_snapshot(info, ARRAYLEN(info), NULL, NULL))
			__atomic_add_fetch(&test->errors, 1, __ATOMIC_RELAXED);
		if (dev)
			netdev_put(dev);
		dev = netdev_get_by_index(test->dev->ifindex);
		if (dev != test->dev)
			__atomic_add_fetch(&test->errors, 1, __ATOMIC_RELAXED);
		if (dev)
			netdev_put(dev);
		reads++;
	} while (timer_read_milliseconds() < deadline);
out:
	if (test)
		__atomic_store_n(&test->stop, true, __ATOMIC_RELEASE);
	if (started) {
		join_error = task_join(sender, NULL);
		drained = !join_error;
		task_msleep(1);
	} else if (sender) {
		task_free(sender);
	}
	if (registered) {
		int cleanup;

		irq_disable(REGISTRY_TEST_SGI);
		cleanup = irq_unregister_handler(REGISTRY_TEST_SGI, registry_irq, test);
		if (cleanup)
			drained = false;
		if (!r)
			r = cleanup;
	}
	if (join_error && !r)
		r = join_error;
	if (test)
		hits = __atomic_load_n(&test->hits, __ATOMIC_ACQUIRE);
	if (started) {
		queue_check(!join_error,
			    "join the completion IRQ sender before releasing its context");
		queue_check(!r && reads && hits &&
			    !__atomic_load_n(&test->errors, __ATOMIC_RELAXED),
			    "registry lookups and snapshots progress across hard IRQ get, wake and put");
	}
	if (drained) {
		if (fixture)
			queue_cleanup(fixture);
		free(test);
	}
	if (task_bind_cpu(task_current(), binding))
		r = EBUSY;
	task_yield();
	log_info("netdev registry IRQ self test done: %u checks, %u failures, %u IRQs, %u reads",
		 checks, failures, hits, reads);
	return r ? r : failures ? EIO : 0;
skip:
#endif
	log_info("netdev registry IRQ test requires two CPUs and a free SGI");
	return ENOTSUP;
}

REGISTER_DRIVER_SELFTEST(netdev_registry, "netdev-registry",
			 "Network registry across completion IRQs",
			 netdev_registry_selftest, SELFTEST_ALLOW_ENOTSUP);

static int netdev_queue_selftest(void)
{
	checks = failures = 0;
	queue_fifo_case();
	queue_retry_case(false);
	queue_retry_case(true);
	queue_retry_status_case(ENOMEM, false);
	queue_retry_status_case(ENOMEM, true);
	queue_retry_status_case(EBUSY, false);
	queue_retry_status_case(EBUSY, true);
	queue_disabled_case();
	queue_error_case();
	queue_metadata_case();
	queue_config_case();
	queue_lifecycle_case(false, false);
	queue_lifecycle_case(true, false);
	queue_lifecycle_case(false, true);
	queue_lifecycle_case(true, true);
	queue_borrowed_fifo_case();
	queue_borrowed_lifecycle_case(false);
	queue_borrowed_lifecycle_case(true);
	queue_byte_limit_case();
	log_info("netdev queue RAM self test done: %u checks, %u failures", checks, failures);
	return failures ? EIO : 0;
}

REGISTER_DRIVER_SELFTEST(netdev_queue, "netdev-queue", "Deferred network output",
			netdev_queue_selftest, SELFTEST_DEFAULT);
