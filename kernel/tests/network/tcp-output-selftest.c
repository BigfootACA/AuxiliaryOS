// SPDX-License-Identifier: LGPL-3.0-or-later
#include <kernel/tests/selftest.h>
#include "../../network/tcp/tcp-private.h"
#undef TAG
#define TAG "tcp-output-test"

static unsigned int checks, failures;

static void output_check(bool condition, const char *message)
{
	checks++;
	if (!condition) {
		failures++;
		log_error("TCP output retry: %s", message);
	}
}

static void output_ack_case(unsigned int mode)
{
	static const uint8_t payload[] = { 1, 2, 3, 4 };
	inet_flow flow = { 0 };
	tcp_endpoint *endpoint = tcp_endpoint_new(NULL, AF_INET);
	tcp_tx_segment *head, *tail;
	list_queue retired = { 0 };
	uint64_t deadline, before, after, generation;
	list *node;

	inet_address_set_ipv4(&flow.local.address, htonl(0xc0000201));
	inet_address_set_ipv4(&flow.remote.address, htonl(0xc0000202));
	head = tcp_segment_new(&flow, 100, 0, TH_ACK,
			       4096, 0, payload, sizeof(payload));
	tail = tcp_segment_new(&flow, 104, 0, TH_ACK,
			       4096, 0, payload, sizeof(payload));
	output_check(endpoint && head && tail, "allocate an isolated output queue");
	if (!endpoint || !head || !tail)
		goto release;
	spinlock_lock(&endpoint->lock);
	endpoint->state = TCP_ESTABLISHED;
	endpoint->snd_una = endpoint->snd_nxt = 100;
	endpoint->snd_wnd = endpoint->congestion_window = 65535;
	generation = __atomic_load_n(&tcp_timer_wait.generation, __ATOMIC_ACQUIRE);
	tcp_tx_queue_locked(endpoint, head);
	output_check(tcp_timer_deadline_locked(endpoint, 0) == UINT64_MAX &&
		     __atomic_load_n(&tcp_timer_wait.generation, __ATOMIC_ACQUIRE) == generation,
		     "unsent data does not arm a retransmission timer");
	tcp_tx_mark_transmitted_locked(endpoint, head);
	output_check(tcp_timer_deadline_locked(endpoint, 0) == head->deadline &&
		     __atomic_load_n(&tcp_timer_wait.generation, __ATOMIC_ACQUIRE) != generation,
		     "the first successful output notifies the armed retransmission deadline");
	generation = __atomic_load_n(&tcp_timer_wait.generation, __ATOMIC_ACQUIRE);
	tcp_tx_queue_locked(endpoint, tail);
	output_check(tcp_timer_deadline_locked(endpoint, 0) == head->deadline &&
		     __atomic_load_n(&tcp_timer_wait.generation, __ATOMIC_ACQUIRE) == generation,
		     "appending behind transmitted data retains the existing timer notification");
	if (mode == 0)
		tcp_tx_initial_output_result_locked(endpoint, tail, EAGAIN);
	else if (mode == 1)
		tail->nagle_pending = true;
	else if (mode == 2)
		tail->corked = true;
	else {
		tcp_tx_mark_transmitted_locked(endpoint, tail);
		tail->retries = 3;
		tail->rto_retry_pending = true;
		tail->deadline = 1;
	}
	deadline = tail->deadline;
	before = timer_read_milliseconds();
	tcp_tx_retire_locked(endpoint, head->end_sequence + (mode == 4), &retired);
	after = timer_read_milliseconds();
	output_check(!head->queued && tail->queued &&
		     endpoint->snd_una == 104 + (mode == 4) &&
		     endpoint->send_bytes == sizeof(payload) - (mode == 4),
		     "retire only the acknowledged transmitted prefix");
	if (mode == 0) {
		output_check(!tail->transmitted && tail->output_retry_pending &&
			     endpoint->output_retry_count == 1 &&
			     endpoint->notsent_bytes == sizeof(payload) &&
			     tail->deadline == deadline &&
			     tcp_timer_deadline_locked(endpoint, 0) == deadline &&
			     !endpoint->total_rto && !tail->retries,
			     "preserve a local output retry deadline across a prefix ACK");
		tcp_tx_initial_output_result_locked(endpoint, tail, 0);
		output_check(tail->transmitted && !tail->output_retry_pending &&
			     !endpoint->output_retry_count && !endpoint->notsent_bytes &&
			     tail->deadline >= before + tail->rto_ms &&
			     tcp_send_available_locked(endpoint),
			     "start RTO and resume writes after initial output succeeds");
	} else if (mode < 3) {
		output_check(!tail->transmitted && tail->deadline == deadline &&
			     endpoint->notsent_bytes == sizeof(payload) &&
			     tcp_timer_deadline_locked(endpoint, 0) == UINT64_MAX &&
			     (mode == 1 ? tail->nagle_pending : tail->corked),
			     "leave an unsent Nagle or cork tail outside retransmission");
	} else {
		output_check(tail->transmitted && !tail->retries &&
			     !tail->rto_retry_pending && tail->rto_ms == endpoint->rto_ms &&
			     tail->deadline >= before + tail->rto_ms &&
			     tail->deadline <= after + tail->rto_ms,
			     "restart RTO for transmitted data after forward ACK progress");
		deadline = tail->deadline;
		tcp_tx_retire_locked(endpoint, endpoint->snd_una, &retired);
		output_check(tail->deadline == deadline,
			     "retain the transmitted deadline on a duplicate ACK");
	}
	spinlock_unlock(&endpoint->lock);
	while ((node = list_queue_pop(&retired))) {
		container_val(segment, node, tcp_tx_segment, node);
		tcp_tx_put(segment);
	}
 release:
	if (head)
		tcp_tx_put(head);
	if (tail)
		tcp_tx_put(tail);
	if (endpoint)
		tcp_endpoint_put(endpoint);
}

struct output_flush {
	tcp_endpoint *endpoint;
	completion done;
	int result;
};

static int output_flush_worker(void *argument)
{
	struct output_flush *flush = argument;

	flush->result = tcp_flush_nagle(flush->endpoint);
	complete_all(&flush->done);
	return 0;
}

/*
 * An ACK that loopback delivers below an output finds send_lock taken. The
 * flush runs in a task of its own, so that one that waits for the lock fails
 * the check rather than hang the test.
 */
static void output_nagle_flush_case(void)
{
	tcp_endpoint *endpoint = tcp_endpoint_new(NULL, AF_INET);
	struct output_flush flush = { .endpoint = endpoint };
	task *worker;
	uint64_t deadline;
	int r;

	output_check(endpoint, "allocate an endpoint for a held send lock");
	if (!endpoint)
		return;
	endpoint->state = TCP_ESTABLISHED;
	completion_init(&flush.done, "tcp-flush-test");
	worker = task_create_kernel_ex("tcp-flush-test", output_flush_worker,
				       &flush, TASK_PRIORITY_DEFAULT, false);
	(void)mutex_lock_uninterruptible(&endpoint->send_lock);
	if (worker && task_start(worker)) {
		task_free(worker);
		worker = NULL;
	}
	output_check(worker, "start a task to flush below a held send lock");
	r = worker ? wait_for_completion_uninterruptible_timeout(&flush.done, 2000) : ESRCH;
	spinlock_lock(&endpoint->lock);
	deadline = tcp_timer_deadline_locked(endpoint, 5);
	output_check(!r && !flush.result && endpoint->nagle_flush_pending && deadline == 5,
		     "leave the Nagle flush to the timer while the send lock is held");
	spinlock_unlock(&endpoint->lock);
	mutex_unlock(&endpoint->send_lock);
	while (worker && task_join(worker, NULL) == EINTR)
		;
	r = tcp_flush_nagle(endpoint);
	spinlock_lock(&endpoint->lock);
	deadline = tcp_timer_deadline_locked(endpoint, 5);
	output_check(!r && !endpoint->nagle_flush_pending && deadline == UINT64_MAX,
		     "clear the deferred Nagle flush once it ran");
	spinlock_unlock(&endpoint->lock);
	tcp_endpoint_put(endpoint);
}

static int tcp_output_selftest(void)
{
	checks = failures = 0;
	for (unsigned int mode = 0; mode < 5; mode++)
		output_ack_case(mode);
	output_nagle_flush_case();
	log_info("TCP output retry RAM self test done: %u checks, %u failures",
		 checks, failures);
	return failures ? EIO : 0;
}

REGISTER_DRIVER_SELFTEST(tcp_output, "tcp-output", "TCP output retry deadlines",
			tcp_output_selftest, SELFTEST_DEFAULT);
