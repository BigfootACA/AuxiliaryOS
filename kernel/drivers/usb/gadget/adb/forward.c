// SPDX-License-Identifier: LGPL-3.0-or-later
#define TAG "usb-adb"
#include "adb.h"
#include <errno.h>
#include <stdlib.h>
#include <string.h>
#include <kernel/core/log.h>
#include <kernel/fs/filesystem.h>
#include <kernel/net/socket.h>
#include <kernel/task/handoff.h>
#include <kernel/time/timer.h>
#include <netinet/in.h>
#include <poll.h>
#include <sys/socket.h>

struct adb_forward {
	adb_session *session;
	file *stream;
	task *reader;
	uint8_t adb_buffer[ADB_TX_BUFFER_SIZE];
	uint8_t net_buffer[ADB_TX_BUFFER_SIZE];
	bool done;
	unsigned int refs;
};

static void adb_forward_put(struct adb_forward *fwd)
{
	if (!fwd || __atomic_sub_fetch(&fwd->refs, 1, __ATOMIC_ACQ_REL))
		return;
#ifdef CONFIG_SELFTEST
	__atomic_sub_fetch(&fwd->session->state->forward_count, 1,
			   __ATOMIC_ACQ_REL);
#endif
	file_unref(fwd->stream);
	free(fwd);
}

#ifdef CONFIG_SELFTEST
static unsigned int adb_forward_test_hold_ms;

static void adb_forward_test_hold(void)
{
	unsigned int ms = __atomic_exchange_n(&adb_forward_test_hold_ms, 0,
					      __ATOMIC_ACQ_REL);

	if (ms)
		task_msleep(ms);
}
#endif

#ifdef CONFIG_SELFTEST
unsigned int adb_drain_stall_ms = ADB_DRAIN_STALL_MS;
#else
#define adb_drain_stall_ms ADB_DRAIN_STALL_MS
#endif

/*
 * Whether the local side took nothing for too long after the host closed the
 * stream: it would hold the session for good. since is when that began, or 0.
 */
static bool adb_drain_stalled(adb_session *s, uint64_t *since)
{
	uint64_t now;

	if (!adb_session_close_requested(s))
		return false;
	now = timer_read_milliseconds();
	if (!*since) {
		*since = now;
		return false;
	}
	if (now - *since < adb_drain_stall_ms)
		return false;
	log_warn("ADB stream %u closed: %s took nothing for %u ms", s->local_id,
		 s->destination, adb_drain_stall_ms);
	return true;
}

static int adb_forward_transfer(adb_session *s, file *stream, const void *data,
				size_t length)
{
	const uint8_t *at = data;
	uint64_t stalled = 0;

	while (length) {
		size_t done = 0;
		int r;

		if (adb_session_stopped(s))
			return ESHUTDOWN;
		r = file_write(stream, at, length, &done);
		if (r == EAGAIN || r == EINTR) {
			if (adb_drain_stalled(s, &stalled))
				return ETIMEDOUT;
			task_msleep(2);
			continue;
		}
		if (r)
			return r;
		if (!done)
			return ECONNRESET;
		stalled = 0;
		at += done;
		length -= done;
	}
	return 0;
}

int adb_connect_stream(adb_session *s, file *stream,
		       const socket_address *address)
{
	socket *sock = socket_from_file(stream);
	bool connecting = false;
	uint64_t stalled = 0;

	if (!s || !stream || !address)
		return EINVAL;
	if (!sock)
		return ENOTSOCK;
	while (!adb_session_stopped(s)) {
		uint32_t events;
		int error = 0, r;
		socklen_t length = sizeof(error);
		socket_buffer value = {
			.address = (uintptr_t)&error,
			.length = sizeof(error),
		};

		if (adb_session_close_requested(s) && !adb_session_input_pending(s))
			return ESHUTDOWN;
		if (adb_drain_stalled(s, &stalled))
			return ETIMEDOUT;
		if (!connecting) {
			r = socket_connect(sock, address, SOCK_NONBLOCK);
			if (!r)
				return 0;
			if (r == EINPROGRESS || r == EALREADY) {
				connecting = true;
				continue;
			}
			if (r == EAGAIN || r == EINTR) {
				task_msleep(2);
				continue;
			}
			return r;
		}
		events = file_poll(stream, NULL);
		if (events & (POLLERR | POLLHUP)) {
			r = socket_getsockopt(sock, SOL_SOCKET, SO_ERROR, &value,
					      &length);
			if (r)
				return r;
			return error ? error : ECONNREFUSED;
		}
		if (events & POLLOUT) {
			r = socket_getsockopt(sock, SOL_SOCKET, SO_ERROR, &value,
					      &length);
			if (r)
				return r;
			if (error)
				return error;
			r = socket_connect(sock, address, SOCK_NONBLOCK);
			if (!r || r == EISCONN)
				return 0;
			if (r != EALREADY && r != EINPROGRESS)
				return r;
		}
		task_msleep(2);
	}
	return ESHUTDOWN;
}

static void adb_forward_set_done(struct adb_forward *fwd)
{
	__atomic_store_n(&fwd->done, true, __ATOMIC_RELEASE);
	wait_queue_wake_all(&fwd->session->state->changed);
}

static int adb_forward_reader(void *argument)
{
	struct adb_forward *fwd = argument;
	adb_session *s = fwd->session;
	bool draining = false;

#ifdef CONFIG_SELFTEST
	adb_forward_test_hold();
#endif
	while (!adb_session_stopped(s) &&
	       !__atomic_load_n(&fwd->done, __ATOMIC_ACQUIRE)) {
		size_t got = 0;
		int r = file_read(fwd->stream, fwd->net_buffer,
				  sizeof(fwd->net_buffer), &got);

		if (r) {
			if (r == EAGAIN || r == EINTR) {
				task_msleep(2);
				continue;
			}
			break;
		}
		if (!got)
			break;
		r = adb_stream_write(s, fwd->net_buffer, got);
		if (r) {
			/* The host left, but what it sent before may still be on its way. */
			draining = adb_session_close_requested(s);
			break;
		}
	}
	if (!draining)
		adb_forward_set_done(fwd);
	adb_forward_put(fwd);
	return 0;
}

static int adb_forward_parse_address(const char *spec, struct sockaddr_in *addr)
{
	const char *colon = strrchr(spec, ':');
	const char *port_text;
	char *end;
	unsigned long port;

	memzero(addr, sizeof(*addr));
	addr->sin_family = AF_INET;
	if (colon) {
		char host[64];
		size_t length = colon - spec;

		if (length >= sizeof(host))
			return EINVAL;
		memcpy(host, spec, length);
		host[length] = 0;
		if (*host && strcmp(host, "localhost"))
			return EACCES;
		addr->sin_addr.s_addr = htonl(INADDR_LOOPBACK);
		port_text = colon + 1;
	} else {
		addr->sin_addr.s_addr = htonl(INADDR_LOOPBACK);
		port_text = spec;
	}
	if (!*port_text)
		return EINVAL;
	port = strtoul(port_text, &end, 10);
	if (*end || !port || port > 65535)
		return EINVAL;
	addr->sin_port = htons((uint16_t)port);
	return 0;
}

int adb_forward_service(adb_session *s)
{
	struct sockaddr_in addr;
	socket_address sa = { .length = sizeof(addr) };
	file *stream = NULL;
	int r;

	if (strncmp(s->destination, "tcp:", 4))
		return ENOTSUP;
	r = adb_forward_parse_address(s->destination + 4, &addr);
	if (r)
		return r;
	r = socket_create_file(AF_INET, SOCK_STREAM | SOCK_NONBLOCK,
			       IPPROTO_TCP, &stream);
	if (r)
		return r;
	memcpy(sa.data, &addr, sizeof(addr));
	r = adb_connect_stream(s, stream, &sa);
	if (r)
		goto out;
	r = adb_bridge_stream(s, stream);
out:
	file_unref(stream);
	return r;
}

int adb_bridge_stream(adb_session *s, file *stream)
{
	struct adb_forward *fwd;
	socket *sock;
	int r = ESHUTDOWN;

	if (!s || !stream)
		return EINVAL;
	fwd = zalloc(sizeof(*fwd));
	if (!fwd)
		return ENOMEM;
	fwd->refs = 1;
#ifdef CONFIG_SELFTEST
	__atomic_add_fetch(&s->state->forward_count, 1, __ATOMIC_ACQ_REL);
#endif
	fwd->session = s;
	fwd->stream = file_ref(stream);
	sock = socket_from_file(stream);
	fwd->reader = task_create_kernel_ex("adbd-fwd-rx", adb_forward_reader,
					    fwd, TASK_PRIORITY_DEFAULT, false);
	if (!fwd->reader) {
		r = ENOMEM;
		goto done;
	}
	r = adb_set_shell_identity(fwd->reader);
	if (!r && !adb_shell_identity_valid(fwd->reader))
		r = EPERM;
	if (r) {
		task_free(fwd->reader);
		fwd->reader = NULL;
		goto done;
	}
	__atomic_add_fetch(&fwd->refs, 1, __ATOMIC_ACQ_REL);
	r = task_start(fwd->reader);
	if (r) {
		__atomic_sub_fetch(&fwd->refs, 1, __ATOMIC_ACQ_REL);
		task_free(fwd->reader);
		fwd->reader = NULL;
		goto done;
	}
	while (!adb_session_stopped(s) &&
	       !__atomic_load_n(&fwd->done, __ATOMIC_ACQUIRE)) {
		size_t got = 0;
		/* Nothing is received after the close, so look for that first. */
		bool closing = adb_session_close_requested(s);

		r = adb_stream_read(s, fwd->adb_buffer,
				    sizeof(fwd->adb_buffer), &got, false);
		if (r) {
			if (r == EAGAIN) {
				if (closing) {
					r = 0;
					break;
				}
				task_msleep(2);
				continue;
			}
			break;
		}
		if (!got)
			continue;
		r = adb_forward_transfer(s, stream, fwd->adb_buffer, got);
		if (r)
			break;
	}
	if (!r)
		r = adb_session_stopped(s) ? ESHUTDOWN : 0;
	adb_forward_set_done(fwd);
	(void)socket_shutdown(sock, SHUT_RDWR);
	if (!adb_worker_join(s->state, fwd->reader, "adbd-fwd-rx")) {
		adb_forward_put(fwd);
		return ETIMEDOUT;
	}
	fwd->reader = NULL;
done:
	if (fwd->reader &&
	    !adb_worker_join(s->state, fwd->reader, "adbd-fwd-rx")) {
		adb_forward_put(fwd);
		return ETIMEDOUT;
	}
	adb_forward_put(fwd);
	return r;
}

#ifdef CONFIG_SELFTEST
int adb_forward_test_timeout_cleanup(void)
{
	adb_state *state = zalloc(sizeof(*state));
	adb_session session = { .stopped = true };
	file *first = NULL, *second = NULL;
	int r, result = EIO;

	if (!state)
		return ENOMEM;
	spinlock_init(&state->tx_lock);
	state->changed = (wait_queue)wait_queue_initiator("adbd-fwd-test");
	state->configured = state->connected = true;
	session.state = state;
	r = socket_pair_files(AF_UNIX, SOCK_STREAM | SOCK_NONBLOCK, 0, &first,
			      &second);
	if (r)
		goto out;
	__atomic_store_n(&adb_forward_test_hold_ms,
			 ADB_WORKER_JOIN_MS + 1000U, __ATOMIC_RELEASE);
	r = adb_bridge_stream(&session, first);
	if (r != ETIMEDOUT)
		goto out;
	for (unsigned int i = 0; i < 300U; i++) {
		if (!__atomic_load_n(&state->forward_count, __ATOMIC_ACQUIRE))
			break;
		task_msleep(10);
	}
	result = __atomic_load_n(&state->forward_count, __ATOMIC_ACQUIRE) ?
			 ETIMEDOUT : 0;
out:
	file_unref(first);
	file_unref(second);
	free(state);
	return result;
}
#endif
