// SPDX-License-Identifier: LGPL-3.0-or-later
#define TAG "netdev-tx-queue"
#include <limits.h>
#include <kernel/core/kernel.h>
#include <kernel/core/initdata.h>
#include <kernel/core/log.h>
#include <kernel/task/handoff.h>
#include <kernel/time/timer.h>
#include "tx-queue.h"

#define TX_QUEUE_BYTES (4U * 1024U * 1024U)
#define TX_RUN_BUDGET 64U
#define TX_BUSY_RETRY_MS 1U

struct tx_packet {
	list node;
	size_t length;
	uint16_t protocol;
	bool protocol_aware;
	net_packet_offload offload;
	uint8_t data[];
};

static spinlock schedule_lock = spinlock_initiator;
static wait_queue schedule_wait = wait_queue_initiator("netdev-tx-queue");
static net_device *scheduled_head, *scheduled_tail;
static bool worker_ready;

/* Lock order: tx_lock -> dev->lock -> schedule_lock. */
static bool schedule_remove_locked(net_device *dev)
{
	net_device **at = &scheduled_head, *previous = NULL;

	while (*at && *at != dev) {
		previous = *at;
		at = &(*at)->tx_schedule_next;
	}
	if (!*at)
		return false;
	*at = dev->tx_schedule_next;
	if (scheduled_tail == dev)
		scheduled_tail = previous;
	dev->tx_schedule_next = NULL;
	dev->tx_scheduled = false;
	return true;
}

/* A new scheduler entry takes the caller's existing device reference. */
static bool schedule_owned_locked(net_device *dev, uint64_t deadline)
{
	uintn_t flags = spinlock_lock_irqsave(&schedule_lock);
	bool transferred = !dev->tx_scheduled;

	if (transferred) {
		dev->tx_retry_deadline = deadline;
		dev->tx_schedule_next = NULL;
		if (scheduled_tail)
			scheduled_tail->tx_schedule_next = dev;
		else
			scheduled_head = dev;
		scheduled_tail = dev;
		dev->tx_scheduled = true;
	} else if (deadline < dev->tx_retry_deadline) {
		dev->tx_retry_deadline = deadline;
	}
	wait_queue_wake(&schedule_wait);
	spinlock_unlock_irqrestore(&schedule_lock, flags);
	return transferred;
}

static bool queue_ready_locked(const net_device *dev)
{
	return dev->registered && (dev->flags & NETDEV_F_UP) &&
	       !dev->tx_blocked && dev->tx_pending.head;
}

void netdev_tx_queue_kick(net_device *dev)
{
	uintn_t flags;
	bool needed, transferred = false;

	flags = spinlock_lock_irqsave(&dev->lock);
	needed = queue_ready_locked(dev) && !dev->tx_queue_running;
	spinlock_unlock_irqrestore(&dev->lock, flags);
	if (!needed || !netdev_get(dev))
		return;
	flags = spinlock_lock_irqsave(&dev->lock);
	if (queue_ready_locked(dev) && !dev->tx_queue_running)
		transferred = schedule_owned_locked(dev,
			dev->tx_stopped ? UINT64_MAX : 0);
	spinlock_unlock_irqrestore(&dev->lock, flags);
	if (!transferred)
		netdev_put(dev);
}

/* Lifecycle callers have disabled admission and drained all TX activity. */
void netdev_tx_queue_purge(net_device *dev)
{
	list_queue pending;
	list *node;
	uintn_t flags, schedule_flags;
	bool scheduled;

	flags = spinlock_lock_irqsave(&dev->lock);
	if (WARN_ON(dev->tx_queue_running)) {
		spinlock_unlock_irqrestore(&dev->lock, flags);
		return;
	}
	pending = dev->tx_pending;
	dev->tx_pending = (list_queue) { 0 };
	dev->stats.tx_dropped += dev->tx_pending_packets;
	dev->tx_pending_packets = dev->tx_pending_bytes = 0;
	schedule_flags = spinlock_lock_irqsave(&schedule_lock);
	scheduled = schedule_remove_locked(dev);
	spinlock_unlock_irqrestore(&schedule_lock, schedule_flags);
	spinlock_unlock_irqrestore(&dev->lock, flags);
	while ((node = list_queue_pop(&pending))) {
		container_val(packet, node, struct tx_packet, node);
		free(packet);
	}
	if (scheduled)
		netdev_put(dev);
}

static void queue_activity_end_locked(net_device *dev)
{
	if (WARN_ON(!dev->tx_active))
		return;
	if (!--dev->tx_active && (dev->tx_blocked || dev->rx_blocked))
		wait_queue_wake_all(&dev->tx_wait);
}

static uint64_t queue_retry_locked(net_device *dev, uint64_t generation)
{
	uint64_t now = timer_read_milliseconds();

	if (dev->tx_stopped)
		return UINT64_MAX;
	if (dev->tx_wake_generation != generation)
		return 0;
	return now > UINT64_MAX - TX_BUSY_RETRY_MS ? UINT64_MAX :
	       now + TX_BUSY_RETRY_MS;
}

static bool queue_retryable(int status)
{
	return status == EAGAIN || status == ENOSPC ||
	       status == ENOMEM || status == EBUSY;
}

static void queue_finish(net_device *dev, uint64_t deadline, bool resource_busy,
			 uint64_t retry_generation)
{
	uintn_t flags, tx_flags;
	bool transferred = false;

	tx_flags = spinlock_lock_irqsave(&dev->tx_lock);
	flags = spinlock_lock_irqsave(&dev->lock);
	dev->tx_queue_running = false;
	if (queue_ready_locked(dev)) {
		/* A completion can wake the queue before this runner parks it. */
		if (!dev->tx_stopped && (deadline == UINT64_MAX ||
		    (resource_busy && dev->tx_wake_generation != retry_generation)))
			deadline = 0;
		transferred = schedule_owned_locked(dev, deadline);
	}
	queue_activity_end_locked(dev);
	spinlock_unlock_irqrestore(&dev->lock, flags);
	spinlock_unlock_irqrestore(&dev->tx_lock, tx_flags);
	if (!transferred)
		netdev_put(dev);
}

/* Owns one activity slot and one reference, including for inline execution. */
static void queue_run(net_device *dev)
{
	uint64_t deadline = 0, retry_generation = 0;
	uintn_t flags;
	bool resource_busy = false;

	for (unsigned int count = 0; count < TX_RUN_BUDGET; count++) {
		struct tx_packet *packet;
		uint64_t generation;
		int status;

		flags = spinlock_lock_irqsave(&dev->lock);
		if (!queue_ready_locked(dev) || dev->tx_stopped) {
			deadline = UINT64_MAX;
			spinlock_unlock_irqrestore(&dev->lock, flags);
			break;
		}
		packet = container_of(dev->tx_pending.head, struct tx_packet, node);
		generation = dev->tx_wake_generation;
		spinlock_unlock_irqrestore(&dev->lock, flags);
		status = netdev_xmit_queued(dev, packet->protocol, packet->data,
			packet->length, packet->protocol_aware, &packet->offload);
		if (status < 0)
			status = -status;
		flags = spinlock_lock_irqsave(&dev->lock);
		if (queue_retryable(status)) {
			resource_busy = true;
			retry_generation = generation;
			deadline = queue_retry_locked(dev, generation);
			spinlock_unlock_irqrestore(&dev->lock, flags);
			break;
		}
		(void)list_queue_pop(&dev->tx_pending);
		dev->tx_pending_packets--;
		dev->tx_pending_bytes -= sizeof(*packet) + packet->length;
		if (status)
			dev->stats.tx_dropped++;
		spinlock_unlock_irqrestore(&dev->lock, flags);
		free(packet);
	}
	queue_finish(dev, deadline, resource_busy, retry_generation);
}

static bool queue_claim(net_device *dev)
{
	uintn_t tx_flags = spinlock_lock_irqsave(&dev->tx_lock);
	uintn_t flags = spinlock_lock_irqsave(&dev->lock);
	uintn_t schedule_flags;
	bool cancelled = false;
	bool claimed = queue_ready_locked(dev) && !dev->tx_queue_running &&
		       dev->tx_active != UINT_MAX;

	if (claimed) {
		dev->tx_queue_running = true;
		dev->tx_active++;
		schedule_flags = spinlock_lock_irqsave(&schedule_lock);
		cancelled = schedule_remove_locked(dev);
		spinlock_unlock_irqrestore(&schedule_lock, schedule_flags);
	}
	spinlock_unlock_irqrestore(&dev->lock, flags);
	spinlock_unlock_irqrestore(&dev->tx_lock, tx_flags);
	if (cancelled)
		netdev_put(dev);
	return claimed;
}

static int queue_worker(void *argument)
{
	(void)argument;
	for (;;) {
		net_device *dev;
		uintn_t flags;

		sched_handoff_checkpoint();
		flags = spinlock_lock_irqsave(&schedule_lock);

		for (;;) {
			uint64_t now = timer_read_milliseconds(), next = UINT64_MAX;

			for (dev = scheduled_head; dev; dev = dev->tx_schedule_next) {
				if (dev->tx_retry_deadline != UINT64_MAX &&
				    dev->tx_retry_deadline <= now)
					break;
				next = MIN(next, dev->tx_retry_deadline);
			}
			if (dev) {
				(void)schedule_remove_locked(dev);
				break;
			}
			(void)sched_handoff_wait(&schedule_wait, &schedule_lock, &flags,
					next == UINT64_MAX ? 0 : (next > now ? next - now : 1));
		}
		spinlock_unlock_irqrestore(&schedule_lock, flags);
		if (queue_claim(dev))
			queue_run(dev);
		else
			netdev_put(dev);
	}
	return 0;
}

static struct tx_packet *queue_copy(uint16_t protocol, const void *data,
				   size_t length, bool protocol_aware,
				   const net_packet_offload *offload)
{
	struct tx_packet *packet = malloc(sizeof(*packet) + length);

	if (packet) {
		*packet = (struct tx_packet) {
			.length = length, .protocol = protocol,
			.protocol_aware = protocol_aware,
			.offload = offload ? *offload : (net_packet_offload) { 0 },
		};
		memcpy(packet->data, data, length);
	}
	return packet;
}

static int queue_fast(net_device *dev, uint16_t protocol, const void *data,
		      size_t length, bool protocol_aware,
		      const net_packet_offload *offload, uint64_t generation)
{
	struct tx_packet *packet = NULL;
	size_t charge = sizeof(*packet) + length;
	uint64_t deadline = 0;
	uintn_t flags;
	int status, error = 0;
	bool retry;

	status = netdev_xmit_queued(dev, protocol, data, length, protocol_aware, offload);
	if (status < 0)
		status = -status;
	retry = queue_retryable(status);
	if (retry)
		packet = queue_copy(protocol, data, length, protocol_aware, offload);
	flags = spinlock_lock_irqsave(&dev->lock);
	if (retry)
		error = !packet ? ENOMEM : dev->tx_blocked ? EBUSY : 0;
	if (retry && !error) {
		/* Producers may have appended behind the borrowed active frame. */
		packet->node.next = dev->tx_pending.head;
		if (dev->tx_pending.head)
			dev->tx_pending.head->prev = &packet->node;
		else
			dev->tx_pending.tail = &packet->node;
		dev->tx_pending.head = &packet->node;
		dev->tx_pending.count++;
		deadline = queue_retry_locked(dev, generation);
	} else {
		dev->tx_pending_packets--;
		dev->tx_pending_bytes -= charge;
		if (status && !retry)
			dev->stats.tx_dropped++;
	}
	spinlock_unlock_irqrestore(&dev->lock, flags);
	if (retry && !error)
		queue_finish(dev, deadline, true, generation);
	else {
		free(packet);
		queue_run(dev);
	}
	return error ? SETERR(error) : 0;
}

static int queue_submit(net_device *dev, uint16_t protocol, const void *data,
			size_t length, bool protocol_aware,
			const net_packet_offload *offload)
{
	struct tx_packet *packet;
	size_t charge;
	uintn_t tx_flags, flags;
	bool run = false, cancelled = false;
	bool fast;
	uint64_t generation;
	int status;

	if (!dev || !data || !length)
		return SETERR(EINVAL);
	if (length > TX_QUEUE_BYTES - sizeof(*packet))
		return SETERR(EMSGSIZE);
	if (!__atomic_load_n(&worker_ready, __ATOMIC_ACQUIRE))
		return SETERR(EAGAIN);
	if (!netdev_get(dev))
		return SETERR(ENODEV);
	charge = sizeof(*packet) + length;
	tx_flags = spinlock_lock_irqsave(&dev->tx_lock);
	flags = spinlock_lock_irqsave(&dev->lock);
	status = !dev->registered ? ENODEV :
		 !(dev->flags & NETDEV_F_UP) ? ENETDOWN :
		 dev->tx_blocked ? EBUSY : 0;
	if (!status)
		status = netdev_offload_validate_locked(dev, length, offload, NULL);
	if (!status && offload &&
	    (offload->checksum_state != NETDEV_CHECKSUM_NONE ||
	     offload->gso_type != NETDEV_GSO_NONE) && !dev->ops->start_xmit_offload)
		status = EOPNOTSUPP;
	if (!status && !dev->tx_queue_len && !dev->tx_pending_packets) {
		spinlock_unlock_irqrestore(&dev->lock, flags);
		spinlock_unlock_irqrestore(&dev->tx_lock, tx_flags);
		status = offload ? netdev_xmit_offload(dev, data, length, offload) :
			 protocol_aware ? netdev_xmit_protocol(dev, protocol, data, length) :
			 netdev_xmit(dev, data, length);
		netdev_put(dev);
		return status;
	}
	if (!status && (dev->tx_pending_packets >= dev->tx_queue_len ||
		       charge > TX_QUEUE_BYTES - dev->tx_pending_bytes))
		status = EAGAIN;
	if (!status && dev->tx_active == UINT_MAX)
		status = EOVERFLOW;
	if (status) {
		spinlock_unlock_irqrestore(&dev->lock, flags);
		spinlock_unlock_irqrestore(&dev->tx_lock, tx_flags);
		netdev_put(dev);
		return SETERR(status);
	}
	fast = !dev->tx_pending_packets && !dev->tx_queue_running && !dev->tx_stopped;
	generation = dev->tx_wake_generation;
	if (fast) {
		uintn_t schedule_flags = spinlock_lock_irqsave(&schedule_lock);

		cancelled = schedule_remove_locked(dev);
		spinlock_unlock_irqrestore(&schedule_lock, schedule_flags);
		dev->tx_queue_running = true;
	}
	dev->tx_pending_packets++;
	dev->tx_pending_bytes += charge;
	dev->tx_active++;
	spinlock_unlock_irqrestore(&dev->lock, flags);
	spinlock_unlock_irqrestore(&dev->tx_lock, tx_flags);
	if (cancelled)
		netdev_put(dev);
	if (fast)
		return queue_fast(dev, protocol, data, length, protocol_aware, offload,
				  generation);
	packet = queue_copy(protocol, data, length, protocol_aware, offload);
	tx_flags = spinlock_lock_irqsave(&dev->tx_lock);
	flags = spinlock_lock_irqsave(&dev->lock);
	status = !packet ? ENOMEM : dev->tx_blocked ? EBUSY : 0;
	if (status) {
		dev->tx_pending_packets--;
		dev->tx_pending_bytes -= charge;
	} else {
		list_queue_push(&dev->tx_pending, &packet->node);
		if (!dev->tx_queue_running) {
			uintn_t schedule_flags = spinlock_lock_irqsave(&schedule_lock);

			cancelled = schedule_remove_locked(dev);
			spinlock_unlock_irqrestore(&schedule_lock, schedule_flags);
			dev->tx_queue_running = true;
			run = true;
		}
	}
	if (!run)
		queue_activity_end_locked(dev);
	spinlock_unlock_irqrestore(&dev->lock, flags);
	spinlock_unlock_irqrestore(&dev->tx_lock, tx_flags);
	if (cancelled)
		netdev_put(dev);
	if (run)
		queue_run(dev);
	else {
		if (status)
			free(packet);
		netdev_put(dev);
	}
	return status ? SETERR(status) : 0;
}

int netdev_queue_xmit(net_device *dev, const void *packet, size_t length)
{
	return queue_submit(dev, 0, packet, length, false, NULL);
}

int netdev_queue_xmit_protocol(net_device *dev, uint16_t protocol,
			       const void *packet, size_t length)
{
	return queue_submit(dev, protocol, packet, length, true, NULL);
}

int netdev_queue_xmit_offload(net_device *dev, const void *packet, size_t length,
			      const net_packet_offload *offload)
{
	return queue_submit(dev, 0, packet, length, false, offload);
}

static void queue_init(void)
{
	task *worker = task_create_kernel("netdev-tx", queue_worker, NULL);
	int status;

	if (!worker) {
		log_error("create transmit worker failed: %s", strerror(errno));
		return;
	}
	status = task_start(worker);
	if (status) {
		log_error("start transmit worker failed: %s", strerror(status));
		task_free(worker);
		return;
	}
	__atomic_store_n(&worker_ready, true, __ATOMIC_RELEASE);
}
KERNEL_CONSTRUCTOR(queue_init);
