// SPDX-License-Identifier: LGPL-3.0-or-later
#include <stdlib.h>
#include <string.h>
#include <stdatomic.h>
#include <kernel/fs/filesystem.h>
#include <kernel/fs/pipe.h>
#include "../../../drivers/usb/gadget/adb/adb.h"
#include "usb-selftest-private.h"

struct adb_shell_test {
	adb_state state;
	completion frame_ready;
	completion worker_done;
	completion child_started;
	completion input_consumed;
	completion child_woke;
	file *input, *output, *error;
	uint8_t *received;
	size_t length, capacity;
	unsigned int frames;
	bool valid, v2, watch_child;
	bool child_started_signaled, input_expected, input_consumed_signaled;
	bool wake_expected, child_woke_signaled, child_finished;
};

static void adb_shell_notify(adb_state *state)
{
	struct adb_shell_test *test = container_of(state, struct adb_shell_test, state);
	uintn_t flags = spinlock_lock_irqsave(&state->tx_lock);
	adb_tx_frame *frame = &state->tx_frames[state->tx_head];
	bool write = usb_get_le32(&frame->message.command) == ADB_COMMAND_WRTE;

	if (write) {
		test->valid &= frame->payload_length &&
			frame->payload_length <= state->peer_payload &&
			test->length + frame->payload_length <= test->capacity;
		if (test->valid) {
			memcpy(test->received + test->length, frame->payload,
			       frame->payload_length);
			test->length += frame->payload_length;
		}
		test->frames++;
	}
	state->tx_head = (state->tx_head + 1) % ADB_TX_QUEUE_DEPTH;
	state->tx_count--;
	state->tx_active = false;
	spinlock_unlock_irqrestore(&state->tx_lock, flags);
	if (write)
		complete(&test->frame_ready);
}

static bool adb_shell_test_child_done(void *opaque);

static int adb_shell_test_worker(void *argument)
{
	struct adb_shell_test *test = argument;
	int r = adb_shell_transfer(&test->state.sessions[0], file_ref(test->input),
				  test->output, test->error, test->v2, false, 0,
				  test->watch_child?adb_shell_test_child_done:NULL, test);

	complete(&test->worker_done);
	return r;
}

static bool adb_shell_test_child_done(void *opaque)
{
	struct adb_shell_test *test = opaque;
	adb_session *s = &test->state.sessions[0];
	if (!__atomic_exchange_n(&test->child_started_signaled, true,
				 memory_order_acq_rel))
		complete(&test->child_started);
	if (__atomic_load_n(&test->input_expected, __ATOMIC_ACQUIRE) &&
	    !adb_session_input_pending(s) &&
	    !__atomic_exchange_n(&test->input_consumed_signaled, true,
				 memory_order_acq_rel))
		complete(&test->input_consumed);
	if (__atomic_load_n(&test->wake_expected, __ATOMIC_ACQUIRE) &&
	    !__atomic_exchange_n(&test->child_woke_signaled, true,
				 memory_order_acq_rel))
		complete(&test->child_woke);
	return __atomic_load_n(&test->child_finished, __ATOMIC_ACQUIRE);
}

static void adb_shell_test_state_init(struct adb_shell_test *test,
				      unsigned int peer_payload)
{
	adb_state *state = &test->state;
	adb_session *s = &state->sessions[0];
	spinlock_init(&state->tx_lock);
	state->changed = (wait_queue)wait_queue_initiator("adb-shell-wait-test");
	completion_init(&test->frame_ready, "adb-shell-wait-frame");
	completion_init(&test->worker_done, "adb-shell-worker-done");
	completion_init(&test->child_started, "adb-shell-wait-child");
	completion_init(&test->input_consumed, "adb-shell-input-consumed");
	completion_init(&test->child_woke, "adb-shell-input-woke");
	state->configured = state->connected = true;
	state->peer_payload = peer_payload;
	state->tx_notify = adb_shell_notify;
	s->state = state;
	s->local_id = 3;
	s->remote_id = 7;
	s->active = true;
}

static void adb_shell_test_finish(struct adb_shell_test *test, task **worker,
				  int *code)
{
	if (!*worker)
		return;
	__atomic_store_n(&test->child_finished, true, __ATOMIC_RELEASE);
	wait_queue_wake_all(&test->state.changed);
	(void)task_join(*worker, code);
	*worker = NULL;
}

static bool adb_shell_test_sleeping(task *worker)
{
	bool sleeping;
	sched_lock_acquire();
	sleeping = worker->state == TASK_SLEEP;
	sched_lock_release();
	return sleeping;
}

static void adb_shell_test_idle_wait(void)
{
	struct adb_shell_test *test = zalloc(sizeof(*test));
	file *child_input = NULL, *child_output = NULL;
	task *worker = NULL;
	completion delay;
	int r = ENOMEM, code = 0;
	bool sleeping = false;

	if (!test)
		goto done;
	if ((r = pipe_create(&child_input, &test->input, FILE_NONBLOCK)) ||
	    (r = pipe_create(&test->output, &child_output, FILE_NONBLOCK)))
		goto done;
	file_unref(child_output);
	child_output = NULL;
	test->watch_child = true;
	adb_shell_test_state_init(test, 4096);
	worker = task_create_kernel_ex("adb-shell-idle-test", adb_shell_test_worker,
				       test, TASK_PRIORITY_DEFAULT, false);
	if (!worker) {
		r = ENOMEM;
		goto done;
	}
	if ((r = task_start(worker))) {
		task_free(worker);
		worker = NULL;
		goto done;
	}
	r = wait_for_completion_timeout(&test->child_started, 5000);
	if (!r) {
		int delay_result;
		completion_init(&delay, "adb-shell-idle-sample");
		delay_result = wait_for_completion_timeout(&delay, 25);
		sleeping = adb_shell_test_sleeping(worker);
		check(delay_result == ETIMEDOUT && sleeping,
			"idle shell transfer sleeps instead of polling writable stdin");
		r = 0;
	}
	adb_shell_test_finish(test, &worker, &code);
	check(!code, "finish the idle shell transfer worker");
done:
	if (worker)
		adb_shell_test_finish(test, &worker, &code);
	check(!r, "start the idle shell transfer fixture");
	file_unref(child_input);
	file_unref(child_output);
	if (test) {
		free(test->state.sessions[0].input);
		file_unref(test->input);
		file_unref(test->output);
		file_unref(test->error);
	}
	free(test);
}

/* Output from right before the child ends is sent, though a program it left keeps the pipe. */
static void adb_shell_test_last_output(void)
{
	static const char text[] = "last words";
	struct adb_shell_test *test = zalloc(sizeof(*test));
	file *child_input = NULL, *child_output = NULL;
	task *worker = NULL;
	adb_message ack = { .command = usb_cpu_to_le32(ADB_COMMAND_OKAY),
			    .arg0 = usb_cpu_to_le32(7),
			    .arg1 = usb_cpu_to_le32(3) };
	uint8_t received[32];
	size_t used = 0;
	int r = ENOMEM, code = 0;

	if (!test)
		goto done;
	if ((r = pipe_create(&child_input, &test->input, FILE_NONBLOCK)) ||
	    (r = pipe_create(&test->output, &child_output, FILE_NONBLOCK)))
		goto done;
	test->watch_child = test->valid = true;
	test->received = received;
	test->capacity = sizeof(received);
	adb_shell_test_state_init(test, 4096);
	worker = task_create_kernel_ex("adb-shell-last-output", adb_shell_test_worker,
				       test, TASK_PRIORITY_DEFAULT, false);
	if (!worker) {
		r = ENOMEM;
		goto done;
	}
	if ((r = task_start(worker))) {
		task_free(worker);
		worker = NULL;
		goto done;
	}
	r = wait_for_completion_timeout(&test->child_started, 5000);
	if (!r)
		r = file_write(child_output, text, sizeof(text), &used);
	__atomic_store_n(&test->child_finished, true, __ATOMIC_RELEASE);
	wait_queue_wake_all(&test->state.changed);
	if (!r)
		r = wait_for_completion_timeout(&test->frame_ready, 5000);
	if (!r)
		r = adb_protocol_receive(&test->state, &ack, NULL, 0);
	check(!r && !wait_for_completion_timeout(&test->worker_done, 5000),
	      "end a shell transfer with its child, not with the output pipe");
	check(used == sizeof(text) && test->length == sizeof(text) &&
	      !memcmp(received, text, sizeof(text)),
	      "send what a child wrote right before it ended");
	if (r) {
		uintn_t flags = spinlock_lock_irqsave(&test->state.tx_lock);

		test->state.sessions[0].stopped = true;
		spinlock_unlock_irqrestore(&test->state.tx_lock, flags);
	}
done:
	if (worker)
		adb_shell_test_finish(test, &worker, &code);
	check(!r && !code, "complete the last shell output fixture");
	file_unref(child_input);
	file_unref(child_output);
	if (test) {
		free(test->state.sessions[0].input);
		file_unref(test->input);
		file_unref(test->output);
	}
	free(test);
}

struct adb_shell_wait_test {
	adb_state state;
	task *child;
	completion end, waiting, ended;
	bool unroot_only;
};

static int adb_shell_test_child(void *argument)
{
	struct adb_shell_wait_test *test = argument;

	return wait_for_completion_timeout(&test->end, 10000);
}

static bool adb_shell_test_child_ended(void *opaque)
{
	struct adb_shell_wait_test *test = opaque;
	bool ended;

	sched_lock_acquire();
	ended = test->child->state == TASK_ZOMBIE || test->child->state == TASK_DEAD;
	sched_lock_release();
	return ended;
}

static int adb_shell_test_wait_worker(void *argument)
{
	struct adb_shell_wait_test *test = argument;
	int r = 0;

	complete(&test->waiting);
	while (!r && !adb_shell_test_child_ended(test))
		r = adb_shell_wait_child(&test->state.sessions[0], test->unroot_only,
					 adb_shell_test_child_ended, test);
	complete(&test->ended);
	return r;
}

/* With a reboot under way the end of the connection is no reason to wake. */
static void adb_shell_test_child_wait(bool unroot_only)
{
	struct adb_shell_wait_test *test = zalloc(sizeof(*test));
	task *worker = NULL;
	completion delay;
	bool sleeping;
	int r = ENOMEM, code = 0;

	if (!test)
		goto done;
	spinlock_init(&test->state.tx_lock);
	test->state.changed = (wait_queue)wait_queue_initiator("adb-shell-child-test");
	completion_init(&test->end, "adb-shell-child-end");
	completion_init(&test->waiting, "adb-shell-child-waiting");
	completion_init(&test->ended, "adb-shell-child-ended");
	completion_init(&delay, "adb-shell-child-sample");
	test->state.configured = test->state.connected = true;
	test->state.sessions[0].state = &test->state;
	test->state.sessions[0].active = true;
	test->state.sessions[0].stopped = test->unroot_only = unroot_only;
	test->child = task_create_kernel_ex("adb-shell-child", adb_shell_test_child, test,
					    TASK_PRIORITY_DEFAULT, false);
	worker = task_create_kernel_ex("adb-shell-child-wait", adb_shell_test_wait_worker, test,
				       TASK_PRIORITY_DEFAULT, false);
	if (!test->child || !worker || (r = task_start(test->child))) {
		if (test->child)
			task_free(test->child);
		if (worker)
			task_free(worker);
		goto done;
	}
	r = task_start(worker);
	if (r)
		task_free(worker);
	if (!r) {
		(void)wait_for_completion_timeout(&test->waiting, 5000);
		(void)wait_for_completion_timeout(&delay, 25);
		sleeping = adb_shell_test_sleeping(worker);
		complete(&test->end);
		check(sleeping && !wait_for_completion_timeout(&test->ended, 5000),
		      unroot_only ? "wait asleep for a reboot after its connection ended" :
		      "wait asleep for a shell child, until it ends");
		(void)task_join(worker, &code);
	} else {
		complete(&test->end);
	}
	(void)task_join(test->child, NULL);
done:
	check(!r && !code, "complete the shell child wait fixture");
	free(test);
}

static void adb_shell_test_full_stdin(void)
{
	struct adb_shell_test *test = zalloc(sizeof(*test));
	const size_t capacity = ADB_SHELL_OUTPUT_SIZE;
	uint8_t *fill = malloc(capacity), value = 'k';
	file *child_input = NULL, *child_output = NULL;
	task *worker = NULL;
	completion delay;
	int r = ENOMEM, code = 0, consumed = ETIMEDOUT, woke = ETIMEDOUT;
	size_t used = 0;
	bool got_value = false, pipe_filled = false, pipe_drained = false;
	adb_message message = {
		.command = usb_cpu_to_le32(ADB_COMMAND_WRTE),
		.arg0 = usb_cpu_to_le32(7),
		.arg1 = usb_cpu_to_le32(3),
	};

	if (!test || !fill)
		goto done;
	memset(fill, 'f', capacity);
	r = pipe_create_sized(&child_input, &test->input, FILE_NONBLOCK,
			      capacity);
	if (r)
		goto done;
	r = file_write(test->input, fill, capacity, &used);
	if (r || used != capacity) {
		if (!r)
			r = EIO;
		goto done;
	}
	r = pipe_create(&test->output, &child_output, FILE_NONBLOCK);
	if (r)
		goto done;
	pipe_filled = true;
	file_unref(child_output);
	child_output = NULL;
	test->watch_child = true;
	adb_shell_test_state_init(test, 4096);
	worker = task_create_kernel_ex("adb-shell-full-input-test",
				       adb_shell_test_worker, test,
				       TASK_PRIORITY_DEFAULT, false);
	if (!worker) {
		r = ENOMEM;
		goto done;
	}
	if ((r = task_start(worker))) {
		task_free(worker);
		worker = NULL;
		goto done;
	}
	r = wait_for_completion_timeout(&test->child_started, 5000);
	if (r)
		goto finish;
	__atomic_store_n(&test->input_expected, true, __ATOMIC_RELEASE);
	r = adb_protocol_receive(&test->state, &message, &value, sizeof(value));
	if (r)
		goto finish;
	consumed = wait_for_completion_timeout(&test->input_consumed, 5000);
	check(!consumed, "read pending host stdin while the shell pipe is full");
	if (consumed)
		goto finish;
	completion_init(&delay, "adb-shell-input-backpressure");
	(void)wait_for_completion_timeout(&delay, 25);
	check(adb_shell_test_sleeping(worker),
		"block the shell transfer while its stdin pipe is full");
	__atomic_store_n(&test->wake_expected, true, __ATOMIC_RELEASE);
	r = file_read(child_input, fill, capacity, &used);
	check(!r && used == capacity,
		"free a full shell stdin pipe after ADB data is pending");
	if (r || used != capacity)
		goto finish;
	pipe_drained = true;
	woke = wait_for_completion_timeout(&test->child_woke, 500);
	if (!woke)
		got_value = !file_read(child_input, &value, 1, &used) &&
			used == 1 && value == 'k';
	check(!woke && got_value,
		"wake pending ADB stdin when the full shell pipe has space");
finish:
	if (pipe_filled && !pipe_drained && child_input)
		(void)file_read(child_input, fill, capacity, &used);
	adb_shell_test_finish(test, &worker, &code);
	check(!code, "finish the full-stdin shell transfer worker");
done:
	if (worker)
		adb_shell_test_finish(test, &worker, &code);
	check(!r, "start the full-stdin shell transfer fixture");
	file_unref(child_input);
	file_unref(child_output);
	if (test) {
		free(test->state.sessions[0].input);
		file_unref(test->input);
		file_unref(test->output);
		file_unref(test->error);
	}
	free(fill);
	free(test);
}

static void adb_shell_test_run(bool v2, bool stderr_output,
			       unsigned int peer_payload, unsigned int cancel)
{
	struct adb_shell_test *test = zalloc(sizeof(*test));
	uint8_t *data = malloc(ADB_SHELL_OUTPUT_SIZE), key[6] = { 0, 1, 0, 0, 0, 'k' };
	file *child_input = NULL, *child_output = NULL;
	char *destination = NULL;
	task *worker = NULL;
	int r = ENOMEM, code = 0;
	size_t used, payload = peer_payload < 16 ? 32 : ADB_SHELL_OUTPUT_SIZE;
	size_t total = payload + (v2 ? 5 : 0);
	bool input_seen = false;

	if (!test || !data)
		goto done;
	test->received = malloc(total);
	test->capacity = total;
	if (!test->received)
		goto done;
	for (size_t i = 0; i < ADB_SHELL_OUTPUT_SIZE; i++)
		data[i] = i ^ (i >> 8);
	if ((r = pipe_create(&child_input, &test->input, FILE_NONBLOCK)) ||
	    (r = pipe_create_sized(&test->output, &child_output, FILE_NONBLOCK,
				  ADB_SHELL_OUTPUT_SIZE)) ||
	    (r = file_write(child_output, data, payload, &used)))
		goto done;
	check(used == payload,
	      "fill the shell output pipe before starting its forwarding worker");
	file_unref(child_output);
	child_output = NULL;
	if (stderr_output) {
		test->error = test->output;
		test->output = NULL;
		/* stdout has already reached EOF in this stderr-only case. */
		if ((r = pipe_create(&test->output, &child_output, FILE_NONBLOCK)))
			goto done;
		file_unref(child_output);
		child_output = NULL;
	}
	adb_state *state = &test->state;
	adb_session *s = &state->sessions[0];
	adb_message message = { .arg0 = usb_cpu_to_le32(7),
				.arg1 = usb_cpu_to_le32(3) };

	spinlock_init(&state->tx_lock);
	state->changed = (wait_queue)wait_queue_initiator("adb-shell-test");
	completion_init(&test->frame_ready, "adb-shell-frame");
	completion_init(&test->worker_done, "adb-shell-worker-done");
	state->configured = state->connected = true;
	state->peer_payload = peer_payload;
	state->tx_notify = adb_shell_notify;
	s->state = state;
	s->local_id = 3;
	s->remote_id = 7;
	s->active = true;
	if (cancel == 1) {
		if (!(destination = strdup("shell:"))) {
			r = ENOMEM;
			goto done;
		}
		s->destination = destination;
	}
	test->valid = true;
	test->v2 = v2;
	worker = task_create_kernel_ex("adb-shell-test", adb_shell_test_worker,
				       test, TASK_PRIORITY_DEFAULT, false);
	if (!worker)
		r = ENOMEM;
	if (!worker || (r = task_start(worker))) {
		if (worker)
			task_free(worker);
		worker = NULL;
		goto done;
	}
	for (unsigned int frame = 0; frame < (total + peer_payload - 1) / peer_payload; frame++) {
		r = wait_for_completion_timeout(&test->frame_ready, 5000);
		if (r)
			break;
		if (!frame) {
			/* Withhold the first ACK until stdin has arrived. */
			message.command = usb_cpu_to_le32(ADB_COMMAND_WRTE);
			r = adb_protocol_receive(state, &message, v2 ? key : key + 5,
					 v2 ? sizeof(key) : 1);
			if (r || cancel)
				break;
		} else if (frame == 1) {
			uint8_t value = 0;

			input_seen = !file_read(child_input, &value, 1, &used) &&
				used == 1 && value == 'k';
		}
		message.command = usb_cpu_to_le32(ADB_COMMAND_OKAY);
		r = adb_protocol_receive(state, &message, NULL, 0);
		if (r)
			break;
	}
	if (r || cancel) {
		if (cancel == 2) {
			uintn_t flags = spinlock_lock_irqsave(&state->tx_lock);

			state->transport_error = true;
			spinlock_unlock_irqrestore(&state->tx_lock, flags);
			wait_queue_wake_all(&state->changed);
		} else {
			message.command = usb_cpu_to_le32(ADB_COMMAND_CLSE);
			(void)adb_protocol_receive(state, &message, NULL, 0);
		}
	}
	int wait = 0;
	if (cancel) {
		wait = wait_for_completion_timeout(&test->worker_done, 5000);
		if (wait) {
			uintn_t flags = spinlock_lock_irqsave(&state->tx_lock);

			s->stopped = true;
			spinlock_unlock_irqrestore(&state->tx_lock, flags);
			wait_queue_wake_all(&state->changed);
		}
	}
	(void)task_join(worker, &code);
	worker = NULL;
	if (cancel) {
		check(!wait, "peer close or transport failure terminates the shell output transfer");
		if (cancel == 1)
			check(!wait && test->frames == 1,
			      "CLSE drops pending shell output without underflow or extra frames");
		check(!r && code == ESHUTDOWN && test->frames == 1,
		      "cancel buffered shell output on peer close or transport failure while awaiting ACK");
	} else {
		if (peer_payload < total)
			check(input_seen,
			      "deliver shell stdin within one ACK of a full output pipe with a small peer payload");
		check(!r && !code && test->valid && test->length == total &&
		      !memcmp(test->received + (v2 ? 5 : 0), data, payload),
		      "drain buffered raw or shell-v2 output exactly before EOF");
		if (v2)
			check(test->length >= 5 && test->received[0] == (stderr_output ? 2 : 1) &&
			      usb_get_le32(test->received + 1) == payload,
			      "preserve the shell-v2 stdout or stderr header across peer-sized WRTE fragments");
		if (peer_payload >= total)
			check(test->frames == 1,
			      "retain a single full 32 KiB batch for a large-payload noninteractive peer");
	}
done:
	check(!r, "complete the delayed-ACK shell transport fixture");
	file_unref(child_input);
	file_unref(child_output);
	if (test) {
		if (test->state.sessions[0].destination == destination)
			test->state.sessions[0].destination = NULL;
		free(destination);
		free(test->state.sessions[0].input);
		file_unref(test->input);
		file_unref(test->output);
		file_unref(test->error);
		free(test->received);
	}
	free(data);
	free(test);
}

void test_usb_adb_shell(void)
{
	adb_shell_test_idle_wait();
	adb_shell_test_last_output();
	adb_shell_test_child_wait(false);
	adb_shell_test_child_wait(true);
	adb_shell_test_full_stdin();
	adb_shell_test_run(false, false, 4096, 0);
	adb_shell_test_run(true, false, 4096, 0);
	adb_shell_test_run(true, true, 4096, 0);
	adb_shell_test_run(true, true, 3, 0);
	adb_shell_test_run(false, false, 65536, 0);
	adb_shell_test_run(true, true, 65536, 0);
	adb_shell_test_run(false, false, 4096, 1);
	adb_shell_test_run(true, true, 4096, 2);
}
