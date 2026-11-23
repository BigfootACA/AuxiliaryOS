/* SPDX-License-Identifier: LGPL-3.0-or-later */

#ifndef KERNEL_VIDEO_WINDOW_BUFFERQUEUE_PRIVATE_H
#define KERNEL_VIDEO_WINDOW_BUFFERQUEUE_PRIVATE_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include <kernel/task/sync.h>
#include <kernel/video/color.h>

#define WINDOW_BUFFER_QUEUE_SLOT_COUNT 2U
#define WINDOW_BUFFER_QUEUE_DEFAULT_MAX_SLOT_BYTES (64U * 1024U * 1024U)
#define WINDOW_BUFFER_QUEUE_DEFAULT_MAX_OWNER_BYTES (256U * 1024U * 1024U)
#define WINDOW_BUFFER_QUEUE_DEFAULT_MAX_OUTPUT_BYTES (512U * 1024U * 1024U)
#define WINDOW_BUFFER_QUEUE_DEFAULT_MAX_GLOBAL_BYTES (1024U * 1024U * 1024U)
#define WINDOW_BUFFER_QUEUE_DEFAULT_MAX_QUEUES 256U
#define WINDOW_BUFFER_QUEUE_DEFAULT_MAX_OUTPUT_QUEUES 64U

typedef struct window_buffer_queue window_buffer_queue;
typedef struct window_buffer_queue_account window_buffer_queue_account;
typedef struct window_buffer_queue_backing window_buffer_queue_backing;

typedef enum window_buffer_queue_phase {
	WINDOW_BUFFER_QUEUE_FREE = 0,
	WINDOW_BUFFER_QUEUE_RETIRED,
	WINDOW_BUFFER_QUEUE_DEQUEUED,
	WINDOW_BUFFER_QUEUE_QUEUED,
	WINDOW_BUFFER_QUEUE_READING,
	WINDOW_BUFFER_QUEUE_DONE,
	WINDOW_BUFFER_QUEUE_ALLOCATING,
} window_buffer_queue_phase;

typedef enum window_buffer_queue_result {
	WINDOW_BUFFER_QUEUE_RESULT_PENDING = 0,
	WINDOW_BUFFER_QUEUE_RESULT_LATCHED,
	WINDOW_BUFFER_QUEUE_RESULT_CANCELLED,
	WINDOW_BUFFER_QUEUE_RESULT_FAILED,
} window_buffer_queue_result;

typedef enum window_buffer_queue_state {
	WINDOW_BUFFER_QUEUE_ACTIVE = 0,
	WINDOW_BUFFER_QUEUE_STATE_RETIRED,
} window_buffer_queue_state;

typedef struct window_buffer_queue_layout {
	size_t width, height, stride, map_size, buffer_size;
	color_format format;
	uint64_t epoch;
} window_buffer_queue_layout;

typedef struct window_buffer_queue_limits {
	size_t max_slot_bytes;
	size_t max_owner_bytes;
	size_t max_output_bytes;
	size_t max_global_bytes;
	unsigned max_queues;
	unsigned max_output_queues;
} window_buffer_queue_limits;

typedef struct window_buffer_queue_backing_ops {
	int (*alloc)(void *opaque, const window_buffer_queue_layout *layout,
		     window_buffer_queue_backing **backing);
	void (*release)(void *opaque, window_buffer_queue_backing *backing);
} window_buffer_queue_backing_ops;

typedef struct window_buffer_queue_config {
	window_buffer_queue_layout layout;
	uint32_t owner_uid;
	uint32_t output_index;
	window_buffer_queue_account *account;
	const window_buffer_queue_backing_ops *backing_ops;
	void *backing_opaque;
} window_buffer_queue_config;

typedef struct window_buffer_queue_slot_state {
	window_buffer_queue_phase phase;
	window_buffer_queue_result result;
	uint64_t lease, ticket, acquire_seq;
	uint64_t revision;
	int error;
	bool cancelled, released;
} window_buffer_queue_slot_state;

/* The producer owns the returned reference and must put it after unmapping. */
struct window_buffer_queue_backing {
	void *data;
	size_t size, map_size, stride;
	unsigned refs;
	void *opaque;
	void *private_data;
	void (*release)(void *opaque, window_buffer_queue_backing *backing);
	window_buffer_queue_account *account;
	uint32_t owner_uid, output_index;
	size_t charge;
};

extern void window_buffer_queue_limits_default(window_buffer_queue_limits *limits);
extern int window_buffer_queue_account_init(window_buffer_queue_account *account,
					    const window_buffer_queue_limits *limits);
extern window_buffer_queue_account *
window_buffer_queue_account_create(const window_buffer_queue_limits *limits);
extern int window_buffer_queue_account_destroy(window_buffer_queue_account *account);
extern void window_buffer_queue_account_usage(window_buffer_queue_account *account,
					      size_t *owner_bytes, size_t *output_bytes,
					      size_t *global_bytes, unsigned *queues);

extern int window_buffer_queue_create(const window_buffer_queue_config *config,
				      window_buffer_queue **result);
extern int window_buffer_queue_close(window_buffer_queue *queue);
extern int window_buffer_queue_destroy(window_buffer_queue *queue);
/* Complete queued/reading work after the consumer has disconnected. */
extern int window_buffer_queue_consumer_detach(window_buffer_queue *queue,
							 bool acquire_quiesced);

extern int window_buffer_queue_dequeue(window_buffer_queue *queue, uint64_t epoch, uint32_t *slot,
				       uint64_t *lease, window_buffer_queue_backing **backing);
extern int window_buffer_queue_queue(window_buffer_queue *queue, uint64_t epoch, uint32_t slot,
				     uint64_t lease, uint64_t acquire_seq, uint64_t *ticket);
extern int window_buffer_queue_cancel(window_buffer_queue *queue, uint64_t epoch, uint32_t slot,
				      uint64_t lease, uint64_t acquire_seq, uint64_t *ticket);
extern int window_buffer_queue_read_begin(window_buffer_queue *queue, uint64_t epoch,
					  uint32_t *slot, uint64_t *ticket,
					  window_buffer_queue_backing **backing);
extern int window_buffer_queue_copy_complete(window_buffer_queue *queue, uint64_t epoch,
					     uint32_t slot, uint64_t ticket, int error);
extern int window_buffer_queue_ack(window_buffer_queue *queue, uint64_t epoch, uint32_t slot,
				   uint64_t ticket);
extern int window_buffer_queue_slot_info(window_buffer_queue *queue, uint64_t epoch, uint32_t slot,
					 window_buffer_queue_slot_state *info);

extern void window_buffer_queue_backing_get(window_buffer_queue_backing *backing);
extern void window_buffer_queue_backing_put(window_buffer_queue_backing *backing);
extern void *window_buffer_queue_backing_data(window_buffer_queue_backing *backing);
/* Production storage: one sealed SHM staging object per slot. */
extern const window_buffer_queue_backing_ops *window_buffer_queue_staging_ops(void);

/* Selftest-only exhaustion hook; it never wraps the global identifier stream. */
extern void window_buffer_queue_test_set_next_id(uint64_t next_id);
extern uint64_t window_buffer_queue_test_get_next_id(void);
extern void window_buffer_queue_test_set_revision(window_buffer_queue *queue, uint64_t revision);

#endif
