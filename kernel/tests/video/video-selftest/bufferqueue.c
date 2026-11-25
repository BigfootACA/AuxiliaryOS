/* SPDX-License-Identifier: LGPL-3.0-or-later */

#include "video-selftest-private.h"
#include "../../../video/window/bufferqueue-private.h"
#include <kernel/task/task-api.h>

typedef struct window_bufferqueue_test_storage {
	unsigned allocations, frees;
	unsigned release_refs;
	bool fail, invalid;
} window_bufferqueue_test_storage;

static int window_bufferqueue_test_alloc(void *opaque, const window_buffer_queue_layout *layout,
					 window_buffer_queue_backing **result)
{
	window_bufferqueue_test_storage *storage = opaque;
	window_buffer_queue_backing *backing;
	if (!storage || !layout || !result)
		return EINVAL;
	*result = NULL;
	if (storage->fail)
		return ENOMEM;
	backing = zalloc(sizeof(*backing));
	if (!backing)
		return ENOMEM;
	if (storage->invalid) {
		backing->size = layout->buffer_size;
		backing->map_size = layout->map_size;
		backing->stride = layout->stride;
		backing->refs = 17;
		storage->allocations++;
		*result = backing;
		return 0;
	}
	backing->data = malloc(layout->map_size);
	if (!backing->data) {
		free(backing);
		return ENOMEM;
	}
	backing->size = layout->buffer_size;
	backing->map_size = layout->map_size;
	backing->stride = layout->stride;
	storage->allocations++;
	*result = backing;
	return 0;
}

static void window_bufferqueue_test_release(void *opaque, window_buffer_queue_backing *backing)
{
	window_bufferqueue_test_storage *storage = opaque;
	if (storage)
		storage->frees++;
	if (storage && backing)
		storage->release_refs = backing->refs;
	if (backing) {
		free(backing->data);
		free(backing);
	}
}

static const window_buffer_queue_backing_ops window_bufferqueue_test_ops = {
    .alloc = window_bufferqueue_test_alloc,
    .release = window_bufferqueue_test_release,
};

static window_buffer_queue_account *window_bufferqueue_test_account(size_t owner_bytes,
								    unsigned max_queues)
{
	window_buffer_queue_limits limits = {
	    .max_slot_bytes = PAGE_SIZE,
	    .max_owner_bytes = owner_bytes,
	    .max_output_bytes = PAGE_SIZE * 4U,
	    .max_global_bytes = PAGE_SIZE * 8U,
	    .max_queues = max_queues,
	    .max_output_queues = max_queues,
	};
	return window_buffer_queue_account_create(&limits);
}

static int window_bufferqueue_test_queue_at(window_buffer_queue_account *account,
						    window_bufferqueue_test_storage *storage, uint32_t uid,
						    uint32_t output, window_buffer_queue **result)
{
	window_buffer_queue_config config = {
	    .layout = {
		    .width = 2,
		    .height = 2,
		    .stride = 8,
		    .map_size = PAGE_SIZE,
		    .format = FORMAT_RGBA8888,
		    .epoch = 1,
		},
		.owner_uid = uid,
		.output_index = output,
	    .account = account,
	    .backing_ops = &window_bufferqueue_test_ops,
	    .backing_opaque = storage,
	};
	return window_buffer_queue_create(&config, result);
}

static int window_bufferqueue_test_queue(window_buffer_queue_account *account,
						 window_bufferqueue_test_storage *storage, uint32_t uid,
						 window_buffer_queue **result)
{
	return window_bufferqueue_test_queue_at(account, storage, uid, 0, result);
}

static bool window_bufferqueue_test_state(window_buffer_queue *queue, uint32_t slot,
					  window_buffer_queue_phase phase,
					  window_buffer_queue_result result, bool released)
{
	window_buffer_queue_slot_state state = {0};
	return !window_buffer_queue_slot_info(queue, 1, slot, &state) && state.phase == phase &&
	       state.result == result && state.released == released;
}

typedef struct window_bufferqueue_race_worker {
	window_buffer_queue_account *account;
	window_bufferqueue_test_storage storage;
	uint32_t uid, output;
	unsigned errors;
} window_bufferqueue_race_worker;

static int window_bufferqueue_race_run(void *arg)
{
	window_bufferqueue_race_worker *worker = arg;
	for (unsigned i = 0; i < 8; i++) {
		window_buffer_queue *queue = NULL;
		window_buffer_queue_backing *backing = NULL;
		uint32_t slot = 0;
		uint64_t lease = 0, ticket = 0;
		int r;

		r = window_bufferqueue_test_queue_at(worker->account, &worker->storage,
							      worker->uid, worker->output, &queue);
		if (r)
			worker->errors++;
		if (!queue)
			continue;
		r = window_buffer_queue_dequeue(queue, 1, &slot, &lease, &backing);
		if (r || !backing)
			worker->errors++;
		if (!r) {
			if (window_buffer_queue_cancel(queue, 1, slot, lease, 0, &ticket))
				worker->errors++;
			window_buffer_queue_backing_put(backing);
		}
		if (window_buffer_queue_close(queue) || window_buffer_queue_close(queue))
			worker->errors++;
		if (window_buffer_queue_destroy(queue) ||
		    window_buffer_queue_destroy(queue) != ENOENT)
			worker->errors++;
	}
	return 0;
}

void test_window_bufferqueue(void)
{
	window_buffer_queue_account *account = NULL, *retained_account = NULL;
	window_buffer_queue *queue = NULL, *retained_queue = NULL, *other_queue = NULL;
	window_buffer_queue_backing *a = NULL, *b = NULL, *read = NULL, *held = NULL;
	window_bufferqueue_test_storage storage = {0}, retained_storage = {0};
	uint32_t slot_a = 0, slot_b = 0, read_slot = 0;
	uint64_t lease_a = 0, lease_b = 0, ticket_a = 0, ticket_b = 0, read_ticket = 0;
	uint64_t id_seed;
	int r;

	account = window_bufferqueue_test_account(PAGE_SIZE * 4U, 64);
	check(account != NULL, "buffer queue accounting initializes");
	if (!account)
		return;
	id_seed = window_buffer_queue_test_get_next_id();
	r = window_bufferqueue_test_queue(account, &storage, 100, &queue);
	check(!r && queue, "two-slot queue creates with bounded storage");
	if (r)
		goto out;
	r = window_buffer_queue_dequeue(queue, 1, &slot_a, &lease_a, &a);
	check(!r && slot_a == 0 && lease_a && a, "first dequeue obtains slot zero and a lease");
	if (r)
		goto out;
	window_buffer_queue_backing_get(a);
	held = a;
	memset(window_buffer_queue_backing_data(a), 0x11, a->size);
	check(window_buffer_queue_dequeue(queue, 1, &slot_b, &lease_b, &b) == EAGAIN,
	      "a second dequeue is blocked while one lease is being drawn");
	r = window_buffer_queue_queue(queue, 1, slot_a, lease_a, 0, &ticket_a);
	check(!r && ticket_a, "queue assigns a nonzero release ticket");
	check(window_buffer_queue_queue(queue, 1, slot_a, lease_a, 0, &ticket_b) == EBUSY,
	      "duplicate queue cannot transfer a submitted lease twice");
	r = window_buffer_queue_dequeue(queue, 1, &slot_b, &lease_b, &b);
	check(!r && slot_b == 1 && lease_b && lease_b != lease_a && b,
	      "second slot is independently writable while the first is queued");
	if (!r) {
		memset(window_buffer_queue_backing_data(b), 0x22, b->size);
		check(a != b && memcmp(window_buffer_queue_backing_data(a),
				     window_buffer_queue_backing_data(b), a->size),
		      "two slots retain independent backing pixels");
		check(!window_buffer_queue_queue(queue, 1, slot_b, lease_b, 0, &ticket_b),
		      "second slot queues after the first without overwriting it");
	}
	check(window_buffer_queue_dequeue(queue, 1, &slot_b, &lease_b, &read) == EAGAIN,
	      "one dequeued slot and two in-flight results apply bounded backpressure");
	r = window_buffer_queue_read_begin(queue, 1, &read_slot, &read_ticket, &read);
	check(!r && read_slot == slot_a && read_ticket == ticket_a && read == a,
	      "consumer takes the FIFO head before the later ticket");
	if (!r) {
		check(window_buffer_queue_copy_complete(queue, 1, read_slot, read_ticket, 0) == 0,
		      "successful copy completes the first ticket");
		window_buffer_queue_backing_put(read), read = NULL;
	}
	check(window_bufferqueue_test_state(queue, slot_a, WINDOW_BUFFER_QUEUE_DONE,
					    WINDOW_BUFFER_QUEUE_RESULT_LATCHED, true),
	      "latched result waits for acknowledgement");
	r = window_buffer_queue_read_begin(queue, 1, &read_slot, &read_ticket, &read);
	check(!r && read_slot == slot_b && read_ticket == ticket_b,
	      "consumer takes the second ticket only after the FIFO head");
	if (!r) {
		check(window_buffer_queue_copy_complete(queue, 1, read_slot, read_ticket, EIO) == 0,
		      "copy failure becomes a terminal failed result");
		window_buffer_queue_backing_put(read), read = NULL;
	}
	check(window_bufferqueue_test_state(queue, slot_b, WINDOW_BUFFER_QUEUE_DONE,
					    WINDOW_BUFFER_QUEUE_RESULT_FAILED, true),
	      "failed copy still permits safe acknowledgement");
	check(window_buffer_queue_dequeue(queue, 1, &slot_b, &lease_b, &read) == EAGAIN,
	      "unacknowledged terminal results keep both credits occupied");
	check(window_buffer_queue_ack(queue, 1, slot_a, ticket_a) == 0,
	      "acknowledgement returns the first slot credit");
	check(window_buffer_queue_ack(queue, 1, slot_a, ticket_a) == ESTALE,
	      "duplicate acknowledgement is stale");
	window_buffer_queue_backing_put(a), a = NULL;
	check(window_buffer_queue_dequeue(queue, 1, &slot_a, &lease_a, &a) == 0,
	      "acknowledging one result restores exactly one dequeue credit");
	if (a) {
		check(window_buffer_queue_cancel(queue, 1, slot_a, lease_a, 0, &ticket_a) == 0,
		      "the restored credit can be cancelled without a fence");
		window_buffer_queue_backing_put(a), a = NULL;
	}
	check(window_buffer_queue_ack(queue, 1, slot_b, ticket_b) == 0,
	      "failed result acknowledgement returns the second credit");
	window_buffer_queue_backing_put(b), b = NULL;
	check(window_buffer_queue_dequeue(queue, 1, &slot_a, &lease_a, &a) == 0,
	      "acknowledging one frame allows the slot to be reused");
	if (a) {
		check(window_buffer_queue_cancel(queue, 1, slot_a, lease_a, 0, &ticket_a) == 0 &&
			  ticket_a == 0,
		      "cancel without a producer fence immediately returns a slot");
		window_buffer_queue_backing_put(a), a = NULL;
	}
	check(window_buffer_queue_dequeue(queue, 1, &slot_a, &lease_a, &a) == 0,
	      "a fresh lease can be issued after cancellation");
	if (a) {
		check(window_buffer_queue_cancel(queue, 1, slot_a, lease_a, 9, &ticket_a) == 0 &&
			  ticket_a,
		      "cancel with pending producer work creates a safe discard ticket");
		check(window_buffer_queue_cancel(queue, 1, slot_a, lease_a, 9, &ticket_b) == EBUSY,
		      "a discard ticket cannot be cancelled a second time");
		check(!window_buffer_queue_read_begin(queue, 1, &read_slot, &read_ticket, &read),
		      "discard tickets still pass through the consumer completion point");
		check(!window_buffer_queue_copy_complete(queue, 1, read_slot, read_ticket, 0),
		      "discard completion never reads or publishes producer pixels");
		window_buffer_queue_backing_put(read), read = NULL;
		check(window_bufferqueue_test_state(queue, slot_a, WINDOW_BUFFER_QUEUE_DONE,
						    WINDOW_BUFFER_QUEUE_RESULT_CANCELLED, true),
		      "discard completes as cancelled");
		check(!window_buffer_queue_ack(queue, 1, slot_a, ticket_a),
		      "cancelled result can be acknowledged");
		window_buffer_queue_backing_put(a), a = NULL;
	}
	check(window_buffer_queue_dequeue(queue, 2, &slot_a, &lease_a, &a) == ESTALE,
	      "an old layout epoch cannot borrow a slot");
	window_buffer_queue_backing_put(held), held = NULL;

	{
		window_buffer_queue *close_queue = NULL;
		window_buffer_queue_backing *close_backing = NULL;
		window_buffer_queue_backing *rejected_backing = NULL;
		uint32_t close_slot = 0;
		uint64_t close_lease = 0, close_ticket = 0;

		r = window_bufferqueue_test_queue(account, &storage, 200, &close_queue);
		check(!r && close_queue, "close fixture creates a queue");
		if (!r) {
			check(!window_buffer_queue_dequeue(close_queue, 1, &close_slot,
							  &close_lease, &close_backing),
			      "close fixture obtains a queued backing");
			check(!window_buffer_queue_queue(close_queue, 1, close_slot, close_lease,
							  0, &close_ticket),
			      "close fixture submits a queued ticket");
			check(!window_buffer_queue_close(close_queue),
			      "close retires a queued producer");
			r = window_buffer_queue_read_begin(close_queue, 1, &read_slot,
						   &read_ticket, &read);
			check(r == ENODEV,
			      "retired queue rejects a new consumer read");
			check(window_buffer_queue_dequeue(close_queue, 1, &close_slot, &close_lease,
								 &rejected_backing) == ENODEV,
			      "retired queue rejects a new producer lease");
			check(window_buffer_queue_queue(close_queue, 1, close_slot, close_lease, 0,
								&close_ticket) == ENODEV,
			      "retired queue rejects a new queue action");
			if (close_backing) {
				window_buffer_queue_backing_put(close_backing);
				close_backing = NULL;
			}
			if (!r) {
				(void)window_buffer_queue_copy_complete(close_queue, 1, read_slot,
								       read_ticket, 0);
				if (read) {
					window_buffer_queue_backing_put(read);
					read = NULL;
				}
				(void)window_buffer_queue_ack(close_queue, 1, read_slot, read_ticket);
			}
			check(window_buffer_queue_destroy(close_queue) == 0,
			      "closed queued fixture drains and destroys");
			close_queue = NULL;
		}
		if (close_backing)
			window_buffer_queue_backing_put(close_backing);
		if (close_queue)
			(void)window_buffer_queue_destroy(close_queue);
	}

	{
		window_buffer_queue *close_queue = NULL;
		window_buffer_queue_backing *close_backing = NULL;
		uint32_t close_slot = 0;
		uint64_t close_lease = 0, close_ticket = 0;

		r = window_bufferqueue_test_queue(account, &storage, 201, &close_queue);
		check(!r && close_queue, "reading close fixture creates a queue");
		if (!r) {
			check(!window_buffer_queue_dequeue(close_queue, 1, &close_slot,
							  &close_lease, &close_backing),
			      "reading close fixture obtains a backing");
			check(!window_buffer_queue_queue(close_queue, 1, close_slot, close_lease,
							  0, &close_ticket),
			      "reading close fixture submits a ticket");
			check(!window_buffer_queue_read_begin(close_queue, 1, &read_slot,
							    &read_ticket, &read),
			      "reading close fixture starts a consumer read");
			check(!window_buffer_queue_close(close_queue),
			      "close retires an active consumer read");
			check(!window_buffer_queue_copy_complete(close_queue, 1, read_slot,
							       read_ticket, 0),
			      "close completes an active read as cancelled");
			if (read) {
				window_buffer_queue_backing_put(read);
				read = NULL;
			}
			check(window_bufferqueue_test_state(close_queue, close_slot,
							    WINDOW_BUFFER_QUEUE_DONE,
							    WINDOW_BUFFER_QUEUE_RESULT_CANCELLED, true),
			      "closed active read cannot latch a candidate");
			check(!window_buffer_queue_ack(close_queue, 1, close_slot, close_ticket),
			      "closed active read can release its slot");
			if (close_backing) {
				window_buffer_queue_backing_put(close_backing);
				close_backing = NULL;
			}
			check(window_buffer_queue_destroy(close_queue) == 0,
			      "closed active fixture destroys after acknowledgement");
			close_queue = NULL;
		}
		if (close_backing)
			window_buffer_queue_backing_put(close_backing);
		if (close_queue)
			(void)window_buffer_queue_destroy(close_queue);
	}

	{
		window_buffer_queue *detach_queue = NULL;
		window_buffer_queue_backing *detach_backing = NULL;
		uint32_t detach_slot = 0;
		uint64_t detach_lease = 0, detach_ticket = 0;

		r = window_bufferqueue_test_queue(account, &storage, 202, &detach_queue);
		check(!r && detach_queue, "consumer detach fixture creates a queue");
		if (!r) {
			check(!window_buffer_queue_dequeue(detach_queue, 1, &detach_slot,
								  &detach_lease, &detach_backing),
			      "consumer detach fixture obtains a backing");
			check(!window_buffer_queue_queue(detach_queue, 1, detach_slot,
								 detach_lease, 9, &detach_ticket),
			      "consumer detach fixture submits a fenced ticket");
			check(!window_buffer_queue_close(detach_queue),
			      "consumer detach fixture retires its producer");
			check(window_buffer_queue_consumer_detach(detach_queue, false) == EBUSY,
			      "detach waits for an outstanding producer fence");
			check(!window_buffer_queue_consumer_detach(detach_queue, true),
			      "consumer detach drains a retired queued ticket");
			if (detach_backing) {
				window_buffer_queue_backing_put(detach_backing);
				detach_backing = NULL;
			}
			check(!window_buffer_queue_close(detach_queue),
			      "close is idempotent after consumer detach");
			check(!window_buffer_queue_destroy(detach_queue),
			      "consumer detach permits queue destruction");
			check(window_buffer_queue_destroy(detach_queue) == ENOENT,
			      "destroying a retired queue twice is rejected");
			detach_queue = NULL;
		}
		if (detach_backing)
			window_buffer_queue_backing_put(detach_backing);
		if (detach_queue)
			(void)window_buffer_queue_destroy(detach_queue);
	}

	{
		window_buffer_queue *detach_read_queue = NULL;
		window_buffer_queue_backing *producer_backing = NULL, *consumer_backing = NULL;
		uint32_t detach_slot = 0, detach_read_slot = 0;
		uint64_t detach_lease = 0, detach_ticket = 0, detach_read_ticket = 0;

		r = window_bufferqueue_test_queue(account, &storage, 203, &detach_read_queue);
		check(!r && detach_read_queue, "active read detach fixture creates a queue");
		if (!r) {
			check(!window_buffer_queue_dequeue(detach_read_queue, 1, &detach_slot,
								  &detach_lease, &producer_backing),
			      "active read detach fixture obtains a backing");
			check(!window_buffer_queue_queue(detach_read_queue, 1, detach_slot, detach_lease,
								 0, &detach_ticket),
			      "active read detach fixture queues a ticket");
			check(!window_buffer_queue_read_begin(detach_read_queue, 1, &detach_read_slot,
								       &detach_read_ticket, &consumer_backing),
			      "active read detach fixture starts a read");
			check(!window_buffer_queue_close(detach_read_queue),
			      "active read detach fixture retires the queue");
			check(!window_buffer_queue_consumer_detach(detach_read_queue, true),
			      "consumer disappearance drains an active read safely");
			consumer_backing = NULL;
			if (producer_backing) {
				window_buffer_queue_backing_put(producer_backing);
				producer_backing = NULL;
			}
			check(!window_buffer_queue_destroy(detach_read_queue),
			      "active read detach fixture destroys cleanly");
			detach_read_queue = NULL;
		}
		if (producer_backing)
			window_buffer_queue_backing_put(producer_backing);
		if (consumer_backing)
			window_buffer_queue_backing_put(consumer_backing);
		if (detach_read_queue)
			(void)window_buffer_queue_destroy(detach_read_queue);
	}

	{
		window_buffer_queue *plain_destroy_queue = NULL;
		window_buffer_queue_backing *producer_backing = NULL;
		window_buffer_queue_backing *consumer_backing = NULL;
		uint32_t plain_slot = 0, plain_read_slot = 0;
		uint64_t plain_lease = 0, plain_ticket = 0, plain_read_ticket = 0;

		r = window_bufferqueue_test_queue(account, &storage, 204, &plain_destroy_queue);
		check(!r && plain_destroy_queue, "plain destroy fixture creates a queue");
		if (!r) {
			check(!window_buffer_queue_dequeue(plain_destroy_queue, 1, &plain_slot,
								  &plain_lease, &producer_backing),
			      "plain destroy fixture obtains a backing");
			check(!window_buffer_queue_queue(plain_destroy_queue, 1, plain_slot, plain_lease,
								  0, &plain_ticket),
			      "plain destroy fixture queues a ticket");
			check(!window_buffer_queue_read_begin(plain_destroy_queue, 1, &plain_read_slot,
								      &plain_read_ticket, &consumer_backing),
			      "plain destroy fixture starts a consumer read");
			if (producer_backing) {
				window_buffer_queue_backing_put(producer_backing);
				producer_backing = NULL;
			}
			check(!window_buffer_queue_close(plain_destroy_queue),
			      "plain destroy fixture closes the queue");
			r = window_buffer_queue_destroy(plain_destroy_queue);
			check(r == EBUSY,
			      "plain destroy waits for an active reader instead of detaching it");
			if (r == EBUSY) {
				check(!window_buffer_queue_copy_complete(plain_destroy_queue, 1, plain_read_slot,
										plain_read_ticket, 0),
				      "active reader can finish after plain destroy is refused");
				if (consumer_backing) {
					window_buffer_queue_backing_put(consumer_backing);
					consumer_backing = NULL;
				}
				check(!window_buffer_queue_destroy(plain_destroy_queue),
				      "plain destroy succeeds after the reader releases its reference");
				plain_destroy_queue = NULL;
			} else {
				/* The unfixed path detached and freed this reader; do not double put it. */
				consumer_backing = NULL;
				plain_destroy_queue = NULL;
			}
		}
		if (producer_backing)
			window_buffer_queue_backing_put(producer_backing);
		if (consumer_backing)
			window_buffer_queue_backing_put(consumer_backing);
		if (plain_destroy_queue)
			(void)window_buffer_queue_destroy(plain_destroy_queue);
	}

	{
		window_buffer_queue_account *tombstone_account =
			window_bufferqueue_test_account(PAGE_SIZE, 2);
		window_bufferqueue_test_storage tombstone_storage = {0};
		window_buffer_queue *tombstone_queue = NULL;

		check(tombstone_account != NULL, "retired queue limit fixture initializes");
		if (tombstone_account) {
			for (unsigned i = 0; i < 2; i++) {
				r = window_bufferqueue_test_queue(tombstone_account, &tombstone_storage,
									  220 + i, &tombstone_queue);
				check(!r && tombstone_queue,
				      "retired queue limit fixture creates a bounded queue");
				if (r)
					break;
				check(!window_buffer_queue_destroy(tombstone_queue),
				      "retired queue limit fixture destroys its queue");
				tombstone_queue = NULL;
			}
			check(window_bufferqueue_test_queue(tombstone_account, &tombstone_storage, 222,
								   &tombstone_queue) == ENOSPC,
				      "retired tombstones count toward the queue metadata limit");
			if (tombstone_queue) {
				(void)window_buffer_queue_destroy(tombstone_queue);
				tombstone_queue = NULL;
			}
			check(!window_buffer_queue_account_destroy(tombstone_account),
			      "retired queue limit fixture releases all tombstones");
			free(tombstone_account);
		}
	}

	retained_account = window_bufferqueue_test_account(PAGE_SIZE, 2);
	r = retained_account ? window_bufferqueue_test_queue(retained_account, &retained_storage, 7,
							     &retained_queue)
			     : ENOMEM;
	check(!r && retained_queue, "retirement fixture creates a one-page owner budget");
	if (!r) {
		check(!window_buffer_queue_dequeue(retained_queue, 1, &slot_a, &lease_a, &a),
		      "retirement fixture borrows a backing");
		if (a) {
			window_buffer_queue_backing_get(a);
			held = a;
			check(!window_buffer_queue_queue(retained_queue, 1, slot_a, lease_a, 0,
							 &ticket_a),
			      "retirement fixture queues its frame");
			check(!window_buffer_queue_read_begin(retained_queue, 1, &read_slot,
							      &read_ticket, &read),
			      "retirement fixture starts its read");
			if (read) {
				(void)window_buffer_queue_copy_complete(retained_queue, 1,
									read_slot, read_ticket, 0);
				window_buffer_queue_backing_put(read), read = NULL;
			}
			(void)window_buffer_queue_ack(retained_queue, 1, slot_a, ticket_a);
			window_buffer_queue_backing_put(a), a = NULL;
			check(window_buffer_queue_destroy(retained_queue) == 0,
			      "queue can retire while an external mapping still holds its backing");
			retained_queue = NULL;
			check(window_bufferqueue_test_queue(retained_account, &retained_storage, 7,
							    &other_queue) == 0,
			      "a new queue object is independent of the retired queue");
			if (other_queue) {
				check(window_buffer_queue_dequeue(other_queue, 1, &slot_a, &lease_a,
								  &a) == ENOSPC,
				      "same UID cannot exceed its charge while an old mapping is "
				      "alive");
				check(window_buffer_queue_destroy(other_queue) == 0,
				      "empty replacement queue destroys");
				other_queue = NULL;
			}
			window_buffer_queue_backing_put(held), held = NULL;
			check(!window_buffer_queue_account_destroy(retained_account),
			      "last backing reference releases the owner charge");
			free(retained_account), retained_account = NULL;
		}
	}

	{
		window_buffer_queue *cross_queue = NULL;
		window_buffer_queue_backing *cross_a = NULL, *cross_b = NULL;
		uint32_t cross_slot_a = 0, cross_slot_b = 0;
		uint64_t cross_lease_a = 0, cross_lease_b = 0, cross_ticket = 0;

		r = window_bufferqueue_test_queue(account, &storage, 401, &cross_queue);
		check(!r && cross_queue, "second queue creates for cross-queue checks");
		if (!r) {
			check(!window_buffer_queue_dequeue(queue, 1, &cross_slot_a, &cross_lease_a,
								  &cross_a),
			      "first queue obtains a cross-check lease");
			check(!window_buffer_queue_dequeue(cross_queue, 1, &cross_slot_b,
								   &cross_lease_b, &cross_b),
			      "second queue obtains an independent lease");
			check(window_buffer_queue_queue(cross_queue, 1, cross_slot_b, cross_lease_a,
									 0, &cross_ticket) == ESTALE,
			      "a lease from another queue is rejected");
			check(window_buffer_queue_queue(cross_queue, 1, cross_slot_b, cross_lease_b,
									 0, &cross_ticket) == 0,
			      "the owning queue accepts its lease");
			check(window_buffer_queue_cancel(queue, 1, cross_slot_a, cross_lease_a, 0,
								 &cross_ticket) == 0,
			      "the first queue cancels its own lease");
			check(window_buffer_queue_cancel(cross_queue, 1, cross_slot_b, cross_lease_b, 0,
								 &cross_ticket) == EBUSY,
			      "a queued ticket cannot be cancelled as a lease");
			if (cross_a) {
				window_buffer_queue_backing_put(cross_a);
				cross_a = NULL;
			}
			if (cross_b) {
				window_buffer_queue_backing_put(cross_b);
				cross_b = NULL;
			}
			check(!window_buffer_queue_destroy(cross_queue), "cross-check queue destroys cleanly");
			cross_queue = NULL;
		}
		if (cross_a)
			window_buffer_queue_backing_put(cross_a);
		if (cross_b)
			window_buffer_queue_backing_put(cross_b);
		if (cross_queue)
			(void)window_buffer_queue_destroy(cross_queue);
	}

	{
		window_buffer_queue_account *pressure_account;
		window_buffer_queue *first = NULL, *second = NULL, *other_uid = NULL;
		window_bufferqueue_test_storage pressure_storage = {0};
		window_buffer_queue_backing *first_backing = NULL, *second_backing = NULL;
		uint32_t first_slot = 0, second_slot = 0;
		uint64_t first_lease = 0, second_lease = 0, first_ticket = 0;

		{
			window_buffer_queue_limits pressure_limits = {
				.max_slot_bytes = PAGE_SIZE,
				.max_owner_bytes = PAGE_SIZE,
				.max_output_bytes = PAGE_SIZE * 4U,
				.max_global_bytes = PAGE_SIZE * 8U,
				.max_queues = 3,
				.max_output_queues = 2,
			};
			pressure_account = window_buffer_queue_account_create(&pressure_limits);
		}
		check(pressure_account != NULL, "short quota account initializes");
		if (pressure_account) {
			check(!window_bufferqueue_test_queue(pressure_account, &pressure_storage, 300,
								 &first),
			      "first connection consumes one queue slot");
			check(!window_bufferqueue_test_queue(pressure_account, &pressure_storage, 300,
								 &second),
			      "same UID opens a second connection for quota competition");
			check(!window_bufferqueue_test_queue_at(pressure_account, &pressure_storage, 301,
								       1, &other_uid),
			      "another UID and output can open independently");
			if (first && second && other_uid) {
				check(!window_buffer_queue_dequeue(first, 1, &first_slot, &first_lease,
									&first_backing),
				      "first connection obtains its only charged slot");
				check(window_buffer_queue_dequeue(second, 1, &second_slot, &second_lease,
									&second_backing) == ENOSPC,
				      "same UID quota rejects a second backing");
				check(window_buffer_queue_dequeue(other_uid, 1, &second_slot, &second_lease,
									&second_backing) == 0,
				      "different UID/output has its own quota bucket");
				if (first_backing) {
					check(window_buffer_queue_cancel(first, 1, first_slot, first_lease, 0,
								       &first_ticket) == 0,
					      "first connection can cancel its charged slot");
					window_buffer_queue_backing_put(first_backing);
					first_backing = NULL;
				}
				if (second_backing) {
					(void)window_buffer_queue_cancel(other_uid, 1, second_slot, second_lease,
									 0, &first_ticket);
					window_buffer_queue_backing_put(second_backing);
					second_backing = NULL;
				}
			}
			if (first)
				check(!window_buffer_queue_destroy(first), "first connection destroys cleanly");
			if (second)
				check(!window_buffer_queue_destroy(second), "same UID peer destroys cleanly");
			if (other_uid)
				check(!window_buffer_queue_destroy(other_uid), "second connection destroys cleanly");
			check(!window_buffer_queue_account_destroy(pressure_account),
			      "short quota account removes all owner and output nodes");
			free(pressure_account);
		}
	}

	{
		window_buffer_queue_config config = {
		    .layout = {.width = 2,
			       .height = 2,
			       .stride = 1,
			       .format = FORMAT_RGBA8888,
			       .epoch = 1},
		    .account = account,
		    .backing_ops = &window_bufferqueue_test_ops,
		    .backing_opaque = &storage,
		};
		check(window_buffer_queue_create(&config, &other_queue) == EINVAL,
		      "short stride is rejected before queue publication");
		config.layout.stride = 8, config.layout.map_size = PAGE_SIZE - 1;
		check(window_buffer_queue_create(&config, &other_queue) == EINVAL,
		      "non-page-aligned map size is rejected");
		config.layout.width = SIZE_MAX, config.layout.map_size = 0;
		check(window_buffer_queue_create(&config, &other_queue) == EOVERFLOW,
		      "stride and height arithmetic overflow is rejected");
		config.layout.width = 2, config.layout.map_size = PAGE_SIZE;
		storage.fail = true;
		check(window_buffer_queue_dequeue(queue, 1, &slot_a, &lease_a, &a) == ENOMEM,
		      "backing allocation failure rolls back the lease and charge");
		storage.fail = false;

		{
			size_t owner_before, output_before, global_before;
			unsigned queues_before, frees_before = storage.frees;

			window_buffer_queue_account_usage(account, &owner_before, &output_before,
							 &global_before, &queues_before);
			storage.release_refs = 0;
			storage.invalid = true;
			check(window_buffer_queue_dequeue(queue, 1, &slot_a, &lease_a, &a) == EINVAL,
			      "invalid allocated backing is rejected");
			storage.invalid = false;
			check(storage.frees == frees_before + 1 && storage.release_refs == 0,
			      "invalid backing release callback runs once through its owned reference");
			{
				size_t owner_after, output_after, global_after;
				unsigned queues_after;
				window_buffer_queue_account_usage(account, &owner_after, &output_after,
									 &global_after, &queues_after);
				check(owner_after == owner_before && output_after == output_before &&
							global_after == global_before && queues_after == queues_before,
				      "invalid backing rolls charge, queue and lease state back to baseline");
			}
			check(!window_buffer_queue_dequeue(queue, 1, &slot_a, &lease_a, &a),
			      "invalid backing leaves its slot available for a fresh lease");
			if (a) {
				check(!window_buffer_queue_cancel(queue, 1, slot_a, lease_a, 0, &ticket_a),
				      "fresh lease after invalid backing can be cancelled");
				window_buffer_queue_backing_put(a), a = NULL;
			}
		}
	}

	{
		window_buffer_queue *revision_queue = NULL;
		window_buffer_queue_backing *revision_backing = NULL;
		uint32_t revision_slot = 0;
		uint64_t revision_lease = 0;

		check(!window_bufferqueue_test_queue(account, &storage, 500, &revision_queue),
		      "revision exhaustion fixture creates a queue");
		if (revision_queue) {
			window_buffer_queue_test_set_revision(revision_queue, INT64_MAX);
			check(window_buffer_queue_dequeue(revision_queue, 1, &revision_slot,
								  &revision_lease, &revision_backing) == EOVERFLOW,
			      "revision exhaustion is reported without changing a slot");
			window_buffer_queue_test_set_revision(revision_queue, 1);
			check(!window_buffer_queue_destroy(revision_queue),
			      "revision exhaustion fixture destroys after rollback");
		}
		if (revision_backing)
			window_buffer_queue_backing_put(revision_backing);
	}

	window_buffer_queue_test_set_next_id(INT64_MAX);
	check(window_buffer_queue_dequeue(queue, 1, &slot_a, &lease_a, &a) == EOVERFLOW,
	      "lease exhaustion returns EOVERFLOW instead of wrapping");
	window_buffer_queue_test_set_next_id(id_seed);

	{
		window_bufferqueue_race_worker workers[2] = {
			{.account = account, .uid = 610, .output = 0},
			{.account = account, .uid = 611, .output = 1},
		};
		task*tasks[ARRAY_SIZE(workers)] = {0};

		for (unsigned i = 0; i < ARRAY_SIZE(workers); i++) {
			tasks[i] = task_create_kernel_ex("bufferqueue-race",
								window_bufferqueue_race_run, &workers[i],
								TASK_PRIORITY_DEFAULT, false);
			if (tasks[i] && task_start(tasks[i])) {
				task_free(tasks[i]);
				tasks[i] = NULL;
			}
			check(tasks[i] != NULL, "start concurrent queue/account worker");
		}
		for (unsigned i = 0; i < ARRAY_SIZE(tasks); i++)
			if (tasks[i])
				check(!task_join(tasks[i], NULL), "join concurrent queue/account worker");
		check(!workers[0].errors && !workers[1].errors,
		      "concurrent queue connections preserve quota and teardown state");
	}

out:
	if (read)
		window_buffer_queue_backing_put(read);
	if (a)
		window_buffer_queue_backing_put(a);
	if (b)
		window_buffer_queue_backing_put(b);
	if (held)
		window_buffer_queue_backing_put(held);
	if (queue) {
		(void)window_buffer_queue_destroy(queue);
	}
	if (other_queue)
		(void)window_buffer_queue_destroy(other_queue);
	log_info("bufferqueue primary backing callbacks: allocations=%u frees=%u",
		 storage.allocations, storage.frees);
	check(storage.allocations == storage.frees,
	      "all primary queue backing release callbacks ran");
	if (retained_queue)
		(void)window_buffer_queue_destroy(retained_queue);
	if (retained_account) {
		if (!window_buffer_queue_account_destroy(retained_account))
			free(retained_account);
	}
	if (account) {
		r = window_buffer_queue_account_destroy(account);
		check(!r,
		      "all queue and backing charges return to the baseline");
		free(account);
	}
}
