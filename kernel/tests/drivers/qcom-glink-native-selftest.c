// SPDX-License-Identifier: GPL-2.0-only
#define TAG "qcom-glink-test"
#include <defines.h>
#include <errno.h>
#include <stdint.h>
#include <stdlib.h>
#include <string.h>
#include <kernel/core/log.h>
#include <kernel/task/task-api.h>
#include <kernel/tests/selftest.h>
#include "../../drivers/remoteproc/rpmsg/qcom-glink-native/protocol.h"
#include "../../drivers/remoteproc/rpmsg/qcom-glink-smem.h"

extern int qcom_glink_rpm_selftest(void);

static const uint8_t glink_test_zeroes[8];

struct glink_test_pipe {
	qcom_glink_pipe pipe;
	qcom_glink *glink;
	glink_channel *channel;
	uint8_t data[1024];
	size_t head;
	size_t tail;
	size_t frames;
	size_t frame_offset[8];
	uint16_t frame_command[8];
	uint16_t frame_param1[8];
	uint32_t frame_param2[8];
	unsigned int requests;
	uint32_t request_size;
	bool answer_request;
	bool answered;
};

static size_t glink_test_avail(qcom_glink_pipe *pipe)
{
	struct glink_test_pipe *test = container_of(pipe, struct glink_test_pipe,
						     pipe);

	return test->tail - test->head;
}

static size_t glink_test_tx_avail(qcom_glink_pipe *pipe)
{
	struct glink_test_pipe *test = container_of(pipe, struct glink_test_pipe,
						     pipe);

	return sizeof(test->data) - test->tail;
}

static void glink_test_peek(qcom_glink_pipe *pipe, void *data,
			    unsigned int offset, size_t count)
{
	struct glink_test_pipe *test = container_of(pipe, struct glink_test_pipe,
						     pipe);

	if (offset > test->tail - test->head ||
	    count > test->tail - test->head - offset) {
		memzero(data, count);
		return;
	}
	memcpy(data, test->data + test->head + offset, count);
}

static void glink_test_advance(qcom_glink_pipe *pipe, size_t count)
{
	struct glink_test_pipe *test = container_of(pipe, struct glink_test_pipe,
						     pipe);

	test->head += count;
	if (test->head == test->tail) {
		test->head = 0;
		test->tail = 0;
	}
}

static void glink_test_append(struct glink_test_pipe *test, const void *data,
			      size_t length)
{
	if (length > sizeof(test->data) - test->tail)
		return;
	if (length)
		memcpy(test->data + test->tail, data, length);
	test->tail += length;
}

static void glink_test_write(qcom_glink_pipe *pipe, const void *header,
			     size_t header_length, const void *data,
			     size_t data_length)
{
	struct glink_test_pipe *test = container_of(pipe, struct glink_test_pipe,
						     pipe);
	const glink_message *message = header;
	size_t total = glink_aligned(header_length + data_length);
	size_t start = test->tail;

	if (test->frames < ARRAY_SIZE(test->frame_offset)) {
		test->frame_offset[test->frames] = start;
		test->frame_command[test->frames] =
			glink_le16_to_cpu(message->command);
		test->frame_param1[test->frames] =
			glink_le16_to_cpu(message->param1);
		test->frame_param2[test->frames] =
			glink_le32_to_cpu(message->param2);
		test->frames++;
	}
	glink_test_append(test, header, header_length);
	glink_test_append(test, data, data_length);
	if (total > header_length + data_length)
		glink_test_append(test, glink_test_zeroes,
				  total - header_length - data_length);
}

static int glink_test_write_notify(qcom_glink_pipe *pipe)
{
	(void)pipe;
	return 0;
}

static void glink_test_kick(qcom_glink_pipe *pipe)
{
	struct glink_test_pipe *test = container_of(pipe, struct glink_test_pipe,
						     pipe);
	struct glink_test_pipe *rx;
	size_t offset;
	const glink_message *message;
	struct {
		glink_message message;
		uint32_t size;
		uint32_t id;
	} cdecl_attr_packed intent;
	glink_message ack;
	uint32_t size;

	if (!test->answer_request || test->answered || !test->frames)
		return;
	offset = test->frame_offset[test->frames - 1];
	message = (const glink_message *)(test->data + offset);
	if (glink_le16_to_cpu(message->command) != GLINK_CMD_RX_INTENT_REQ)
		return;
	size = glink_le32_to_cpu(message->param2);
	test->answered = true;
	test->requests++;
	test->request_size = size;
	rx = container_of(test->glink->rx_pipe, struct glink_test_pipe, pipe);
	intent.message.command = glink_cpu_to_le16(GLINK_CMD_INTENT);
	intent.message.param1 = glink_cpu_to_le16(test->channel->rcid);
	intent.message.param2 = glink_cpu_to_le32(1);
	intent.size = glink_cpu_to_le32(size);
	intent.id = 0;
	glink_test_append(rx, &intent, sizeof(intent));
	ack.command = glink_cpu_to_le16(GLINK_CMD_RX_INTENT_REQ_ACK);
	ack.param1 = glink_cpu_to_le16(test->channel->rcid);
	ack.param2 = glink_cpu_to_le32(1);
	glink_test_append(rx, &ack, sizeof(ack));
	qcom_glink_native_rx(test->glink);
}

static void glink_test_pipe_init(struct glink_test_pipe *test)
{
	memzero(test, sizeof(*test));
	test->pipe.length = sizeof(test->data);
	test->pipe.avail = glink_test_avail;
	test->pipe.peek = glink_test_peek;
	test->pipe.advance = glink_test_advance;
	test->pipe.write = glink_test_write;
	test->pipe.kick = glink_test_kick;
}

static unsigned int glink_test_count_intents(list *head)
{
	unsigned int count = 0;

	for (list *entry = head; entry; entry = entry->next)
		count++;
	return count;
}

struct glink_intent_entry {
	uint32_t size;
	uint32_t id;
};

static void glink_test_append_intents(struct glink_test_pipe *test,
				      glink_channel *channel,
				      const struct glink_intent_entry *entries,
				      uint32_t count)
{
	struct {
		glink_message message;
		struct {
			uint32_t size;
			uint32_t id;
		} pair[2];
	} cdecl_attr_packed frame = {
		.message.command = glink_cpu_to_le16(GLINK_CMD_INTENT),
		.message.param1 = glink_cpu_to_le16(channel->rcid),
		.message.param2 = glink_cpu_to_le32(count),
	};

	for (uint32_t i = 0; i < count; i++) {
		frame.pair[i].size = glink_cpu_to_le32(entries[i].size);
		frame.pair[i].id = glink_cpu_to_le32(entries[i].id);
	}
	glink_test_append(test, &frame,
			  sizeof(frame.message) + count * sizeof(frame.pair[0]));
}

struct glink_request_test {
	glink_channel *channel;
	completion entered;
	int result;
};

static int glink_request_worker(void *data)
{
	struct glink_request_test *test = data;

	complete_all(&test->entered);
	test->result = glink_request_remote_intent(test->channel, 4096);
	return 0;
}

struct glink_full_fifo {
	glink_smem_pipe pipe;
	uint32_t index[2];
	uint8_t fifo[64];
	unsigned int kicks;
	bool stuck;
};

/* The remote reads everything up to and including a READ_NOTIF, unless it is stuck. */
static void glink_full_fifo_kick(qcom_glink_pipe *native)
{
	struct glink_full_fifo *full = container_of(native, struct glink_full_fifo, pipe.native);

	full->kicks++;
	if (!full->stuck)
		full->index[0] = full->index[1];
}

static bool glink_full_fifo_test(void)
{
	static const uint8_t frame[8] = {1, 2, 3, 4, 5, 6, 7, 8};
	struct glink_full_fifo *full = zalloc(sizeof(*full));
	qcom_glink *glink = zalloc(sizeof(*glink));
	const glink_message *notify;
	bool good = false;

	if (!full || !glink)
		goto out;
	full->pipe.tail = &full->index[0];
	full->pipe.head = &full->index[1];
	/* only ever compared with NULL: the kick below replaces the one that uses it */
	qcom_glink_smem_tx_init(&full->pipe, (qcom_glink_smem *)full, full->fifo, sizeof(full->fifo));
	full->pipe.native.kick = glink_full_fifo_kick;
	glink->tx_pipe = &full->pipe.native;
	mutex_init(&glink->tx_lock, "glink-full-fifo");
	glink->tx_wait = (wait_queue)wait_queue_initiator("glink-full-fifo");
	full->stuck = true;
	while (full->pipe.native.avail(&full->pipe.native) >= sizeof(frame))
		if (glink_tx(glink, frame, sizeof(frame), NULL, 0, false))
			goto out;
	notify = (const glink_message *)(full->fifo + full->index[1]);
	full->stuck = false;
	full->kicks = 0;
	good = glink_tx(glink, frame, sizeof(frame), NULL, 0, true) == 0 &&
	       full->kicks == 2 && !glink->sent_read_notify &&
	       glink_le16_to_cpu(notify->command) == GLINK_CMD_READ_NOTIF;
out:
	free(full);
	free(glink);
	return good;
}

static int glink_refuse_notify(qcom_glink_pipe *pipe)
{
	(void)pipe;
	return EIO;
}

static int qcom_glink_native_selftest(void)
{
	static const char channel_name[] = "fastrpcglink-apps-dsp";
	static const uint8_t payload[] = {0x12, 0x34, 0x56};
	device dev = {0};
	qcom_glink glink = {0};
	struct glink_test_pipe tx, rx;
	glink_channel *channel;
	glink_intent *intent;
	const glink_message *ack;
	const glink_data_header *data;
	const uint8_t *intent_size;
	unsigned int passed = 0, failed = 0;

	strlcpy(dev.id, "qcom-glink-native-test", sizeof(dev.id));
	glink.dev = &dev;
	glink_test_pipe_init(&tx);
	glink_test_pipe_init(&rx);
	tx.pipe.avail = glink_test_tx_avail;
	tx.pipe.write_notify = glink_test_write_notify;
	glink.rx_pipe = &rx.pipe;
	glink.tx_pipe = &tx.pipe;
	mutex_init(&glink.tx_lock, "glink-test-tx");
	glink.tx_wait = (wait_queue)wait_queue_initiator("glink-test-wait");
	spinlock_init(&glink.channel_lock);
	spinlock_init(&glink.deferred_lock);
	glink.deferred = (list_queue)list_queue_initiator;
	completion_init(&glink.deferred_event, "glink-test-worker");
	channel = glink_get_or_add_channel(&glink, channel_name);
	if (!channel)
		return errno ?: ENOMEM;
	channel->lcid = 1;
	channel->rcid = 1;
	tx.glink = &glink;
	tx.channel = channel;
	tx.answer_request = true;

#define check(condition, message) do { \
	if (condition) \
		passed++; \
	else { \
		failed++; \
		log_error("FAIL: %s", message); \
	} \
} while (0)

	check(!glink_request_remote_intent(channel, 4096),
	      "request a remote RX intent");
	check(tx.requests == 1 && tx.request_size == 4096 &&
	      tx.frames == 1 &&
	      tx.frame_command[0] == GLINK_CMD_RX_INTENT_REQ &&
	      tx.frame_param1[0] == channel->lcid,
	      "send RX_INTENT_REQ on the local channel ID");
	intent = glink_find_intent(channel->remote_intents, 0);
	check(intent && intent->size == 4096,
	      "accept the remote intent with ID zero");

	channel->endpoint_active = true;
	check(!glink_send_data(channel, payload, sizeof(payload), true),
	      "send data through the granted intent");
	check(tx.frames == 2 && tx.frame_command[1] == GLINK_CMD_TX_DATA &&
	      tx.frame_param1[1] == channel->lcid &&
	      tx.frame_param2[1] == 0,
	      "use the zero ID as TX_DATA intent and skip another request");
	data = (const glink_data_header *)(tx.data + tx.frame_offset[1]);
	check(glink_le32_to_cpu(data->chunk_size) == sizeof(payload) &&
	      !memcmp(tx.data + tx.frame_offset[1] + sizeof(*data),
		      payload, sizeof(payload)),
	      "carry the payload after the data header");

	check(glink_handle_intent_request(&glink, 1, 2048) == 0,
	      "grant the remote side's RX intent request");
	check(tx.frames == 4 && tx.frame_command[2] == GLINK_CMD_INTENT &&
	      tx.frame_command[3] == GLINK_CMD_RX_INTENT_REQ_ACK,
	      "advertise an intent before acknowledging the request");
	intent_size = tx.data + tx.frame_offset[2] + sizeof(glink_message);
	ack = (const glink_message *)(tx.data + tx.frame_offset[3]);
	check(glink_le32_to_cpu(*(const uint32_t *)intent_size) == 2048 &&
	      glink_le32_to_cpu(*(const uint32_t *)(intent_size + 4)) == 1 &&
	      glink_le16_to_cpu(ack->param1) == channel->lcid &&
	      glink_le32_to_cpu(ack->param2) == 1,
	      "advertise the requested size and report the grant");
	intent = glink_find_intent(channel->local_intents, 1);
	check(intent && intent->size == 2048,
	      "retain the local intent for the incoming message");
	check(glink_handle_intent_request(&glink, 2, 2048) == ENOENT &&
	      glink_request_remote_intent(channel,
					  GLINK_MAX_MESSAGE_SIZE + 1) ==
		      EMSGSIZE,
	      "reject a missing channel and an oversized request");

	static const struct glink_intent_entry duplicate[] = {
	    {64, 7}, {128, 7}};
	static const struct glink_intent_entry zero_length[] = {{0, 8}};

	glink_clear_intents(channel);
	glink_test_append_intents(&rx, channel, duplicate, 2);
	qcom_glink_native_rx(&glink);
	check(glink_test_count_intents(channel->remote_intents) == 1 &&
		      glink_find_intent(channel->remote_intents, 7),
	      "keep one intent when a frame repeats its ID");
	glink_clear_intents(channel);
	glink_test_append_intents(&rx, channel, zero_length, 1);
	qcom_glink_native_rx(&glink);
	check(!glink_test_count_intents(channel->remote_intents),
	      "drop a zero-length remote intent");
	glink_message oversized = {
	    .command = glink_cpu_to_le16(GLINK_CMD_INTENT),
	    .param1 = glink_cpu_to_le16(channel->rcid),
	    .param2 = glink_cpu_to_le32(UINT32_MAX),
	};

	glink_test_append(&rx, &oversized, sizeof(oversized));
	qcom_glink_native_rx(&glink);
	check(!glink_test_count_intents(channel->remote_intents),
	      "reject an oversized intent count without adding state");
	rx.head = rx.tail = 0;
	channel->intent_request_result = -1;
	glink_message stale = {
	    .command = glink_cpu_to_le16(GLINK_CMD_RX_INTENT_REQ_ACK),
	    .param1 = glink_cpu_to_le16(channel->rcid),
	    .param2 = glink_cpu_to_le32(1),
	};

	glink_test_append(&rx, &stale, sizeof(stale));
	qcom_glink_native_rx(&glink);
	check(channel->intent_request_result == -1,
	      "ignore an intent ACK that has no active request");

	struct glink_request_test request = {
	    .channel = channel,
	    .result = EINVAL,
	};
	task *worker = NULL;
	size_t frames = tx.frames;
	int code = -1;

	completion_init(&request.entered, "glink-request-test");
	glink_clear_intents(channel);
	tx.answered = false;
	check(mutex_lock_uninterruptible(&channel->intent_request_lock) == 0,
	      "hold the intent request serialization lock");
	worker = task_create_kernel_ex("glink-intent-request",
				       glink_request_worker, &request,
				       TASK_PRIORITY_DEFAULT, false);
	if (worker && task_start(worker) == 0 &&
	    selftest_wait_completion(&request.entered) == 0) {
		task_msleep(10);
		check(tx.frames == frames,
		      "block a simultaneous requester before it transmits");
		mutex_unlock(&channel->intent_request_lock);
		check(task_join(worker, &code) == 0 && !code &&
			      request.result == 0 && tx.frames == frames + 1,
		      "serialize simultaneous intent requesters");
	} else {
		mutex_unlock(&channel->intent_request_lock);
		check(false, "start a simultaneous intent requester");
	}

	glink_channel *other = glink_get_or_add_channel(&glink, "other");
	glink_intent *kept = other ? glink_alloc_local_intent(other, 64, true) : NULL;
	glink_deferred *deferred;
	unsigned int stale_done = 0, kept_done = 0, wire = 0;

	intent = glink_alloc_local_intent(channel, 64, true);
	check(intent && kept &&
		      !glink_queue(&glink, GLINK_CMD_INTERNAL_RX_DONE, 0, 0, NULL, 0, channel, intent) &&
		      !glink_queue(&glink, GLINK_CMD_VERSION, 1, 0, NULL, 0, NULL, NULL) &&
		      !glink_queue(&glink, GLINK_CMD_INTERNAL_RX_DONE, 0, 0, NULL, 0, other, kept) &&
		      !glink_queue(&glink, GLINK_CMD_INTERNAL_RX_DONE, 0, 0, NULL, 0, channel, intent),
	      "queue RX_DONE for two channels");
	glink_clear_intents(channel);
	while ((deferred = glink_dequeue(&glink))) {
		stale_done += deferred->channel == channel;
		kept_done += deferred->channel == other && deferred->intent == kept;
		wire += deferred->command == GLINK_CMD_VERSION;
		free(deferred);
	}
	check(!stale_done, "a closed channel leaves no RX_DONE for its freed intents");
	check(kept_done == 1 && wire == 1, "what other channels and the wire queued stays");
	if (other) {
		glink_clear_intents(other);
		(void)list_obj_strip(&glink.channels, &other->node);
		free(other);
	}

	check(glink_full_fifo_test(), "a full shared memory FIFO asks the remote to read and waits");
	tx.tail = sizeof(tx.data);
	tx.pipe.write_notify = glink_refuse_notify;
	check(glink_tx(&glink, payload, sizeof(payload), NULL, 0, true) == ENOSPC && !glink.sent_read_notify,
	      "a read notification that was not sent is not taken for sent");

	check(!qcom_glink_rpm_selftest(), "RPM message RAM transport and firmware bindings");
	log_info("QCOM GLINK native self test: %u passed, %u failed", passed,
		 failed);
	glink_clear_intents(channel);
	free(channel);
	return failed ? EIO : 0;
#undef check
}

REGISTER_DRIVER_SELFTEST(qcom_glink_native, "qcom-glink-native",
			 "Qualcomm GLINK native intents",
			 qcom_glink_native_selftest, SELFTEST_DEFAULT);
