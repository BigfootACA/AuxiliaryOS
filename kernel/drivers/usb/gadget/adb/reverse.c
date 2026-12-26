// SPDX-License-Identifier: LGPL-3.0-or-later
#define TAG "usb-adb"
#include "adb.h"
#include <errno.h>
#include <stddef.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <kernel/core/log.h>
#include <kernel/fs/filesystem.h>
#include <kernel/mm/memory.h>
#include <kernel/net/socket.h>
#include <kernel/task/eventfd.h>
#include <kernel/task/handoff.h>
#include <kernel/task/poll.h>
#include <kernel/time/timer.h>
#include <netinet/in.h>
#include <poll.h>
#include <sys/socket.h>
#include <sys/time.h>
#include <sys/un.h>

struct adb_reverse_connection {
	adb_state *state;
	struct adb_reverse_rule *rule;
	file *stream;
	adb_session *session;
};

#ifdef CONFIG_SELFTEST
static unsigned int adb_reverse_test_accept_failures;
static unsigned int adb_reverse_test_create_failures;
static enum adb_shell_identity_failure adb_reverse_test_identity_failure;
#endif

static void adb_reverse_reap_stale(adb_state *state);

static bool adb_reverse_rule_active(struct adb_reverse_rule *rule)
{
	bool active;

	(void)mutex_lock_uninterruptible(&rule->state->reverse_lock);
	active = rule->active && rule->state->configured &&
		 rule->state->connected;
	mutex_unlock(&rule->state->reverse_lock);
	return active;
}

static int adb_reverse_device_address(const char *spec,
					 socket_address *address, int *domain,
					 int *protocol)
{
	struct sockaddr_in in = {
		.sin_family = AF_INET,
		.sin_addr.s_addr = htonl(INADDR_LOOPBACK),
	};
	struct sockaddr_un un = { .sun_family = AF_UNIX };
	const char *value;
	char *end;
	unsigned long port;
	size_t length;

	if (!strncmp(spec, "tcp:", 4)) {
		value = spec + 4;
		if (strchr(value, ':') || !*value)
			return EACCES;
		port = strtoul(value, &end, 10);
		if (*end || !port || port > 65535)
			return EINVAL;
		if (port < 1024)
			return EACCES;
		in.sin_port = htons((uint16_t)port);
		*domain = AF_INET;
		*protocol = IPPROTO_TCP;
		address->length = sizeof(in);
		memcpy(address->data, &in, sizeof(in));
		return 0;
	}
	if (strncmp(spec, ADB_LOCAL_ABSTRACT, sizeof(ADB_LOCAL_ABSTRACT) - 1))
		return ENOTSUP;
	value = spec + sizeof(ADB_LOCAL_ABSTRACT) - 1;
	length = strlen(value);
	if (!length || length > ADB_SOCKET_NAME_SIZE)
		return EINVAL;
	un.sun_path[0] = 0;
	memcpy(un.sun_path + 1, value, length);
	*domain = AF_UNIX;
	*protocol = 0;
	address->length = (socklen_t)(offsetof(struct sockaddr_un, sun_path) +
					       1U + length);
	memcpy(address->data, &un, address->length);
	return 0;
}

static int adb_reverse_make_listener(const char *spec, file **out)
{
	socket_address address = { 0 };
	struct timeval timeout = { .tv_usec = 100000 };
	socket_buffer option = {
		.address = (uintn_t)&timeout,
		.length = sizeof(timeout),
	};
	int reuse = 1;
	file *listener = NULL;
	socket *sock;
	int domain, protocol, r;

	if (!out)
		return EINVAL;
	r = adb_reverse_device_address(spec, &address, &domain, &protocol);
	if (r)
		return r;
	r = socket_create_file(domain, SOCK_STREAM, protocol, &listener);
	if (r)
		return r;
	sock = socket_from_file(listener);
	/* AF_UNIX cannot shut down an unconnected listener. */
	r = socket_setsockopt(sock, SOL_SOCKET, SO_RCVTIMEO, &option);
	if (!r && domain == AF_INET) {
		option.address = (uintn_t)&reuse;
		option.length = sizeof(reuse);
		r = socket_setsockopt(sock, SOL_SOCKET, SO_REUSEADDR, &option);
	}
	if (!r)
		r = socket_bind(sock, &address);
	if (!r)
		r = socket_listen(sock, 8);
	if (r) {
		file_unref(listener);
		return r;
	}
	*out = listener;
	return 0;
}

static int adb_reverse_host_spec_valid(const char *spec)
{
	if (!spec || !*spec || strlen(spec) >= ADB_REVERSE_SPEC_SIZE ||
	    strchr(spec, ';'))
		return EINVAL;
	if (!strncmp(spec, ADB_LOCAL_RESERVED, sizeof(ADB_LOCAL_RESERVED) - 1))
		return ENOTSUP;
	if (strncmp(spec, "tcp:", 4) &&
	    strncmp(spec, ADB_LOCAL_ABSTRACT, sizeof(ADB_LOCAL_ABSTRACT) - 1) &&
	    strncmp(spec, ADB_LOCAL_FILESYSTEM, sizeof(ADB_LOCAL_FILESYSTEM) - 1))
		return ENOTSUP;
	return 0;
}

static void adb_reverse_connection_done(struct adb_reverse_connection *conn)
{
	adb_state *state = conn->state;
	struct adb_reverse_rule *rule = conn->rule;

	(void)mutex_lock_uninterruptible(&state->reverse_lock);
	if (state->reverse_connections)
		state->reverse_connections--;
	if (rule->connections)
		rule->connections--;
	mutex_unlock(&state->reverse_lock);
	file_unref(conn->stream);
	free(conn);
}

/* The window is zero unless delayed acknowledgements were negotiated. */
static int adb_reverse_send_open(adb_session *s)
{
	return adb_queue_message(s->state, ADB_COMMAND_OPEN, s->local_id, s->rx_window,
				 s->destination, strlen(s->destination) + 1U);
}

static int adb_reverse_connection_worker(void *argument)
{
	struct adb_reverse_connection *conn = argument;
	adb_session *s = conn->session;
	adb_state *state = conn->state;
	uintn_t flags;
	int r;

	r = adb_reverse_send_open(s);
	flags = spinlock_lock_irqsave(&state->tx_lock);
	while (!r && s->opening && !s->stopped && state->configured &&
	       !state->transport_error) {
		r = sched_handoff_wait(&state->changed, &state->tx_lock, &flags, 0);
		if (r)
			break;
	}
	if (!r && (s->stopped || !s->remote_id))
		r = ESHUTDOWN;
	spinlock_unlock_irqrestore(&state->tx_lock, flags);
	if (!r)
		r = adb_bridge_stream(s, conn->stream);
	if (!adb_session_stopped(s) && s->remote_id)
		(void)adb_queue_message(state, ADB_COMMAND_CLSE, s->local_id,
					s->remote_id, NULL, 0);
	flags = spinlock_lock_irqsave(&state->tx_lock);
	s->finished = true;
	spinlock_unlock_irqrestore(&state->tx_lock, flags);
	adb_reverse_connection_done(conn);
	return r;
}

static int adb_reverse_alloc_session(adb_state *state, const char *destination,
					     adb_session **result)
{
	adb_session *session = NULL;
	char *copy;
	uintn_t flags;

	for (unsigned int i = 0; i < ADB_MAX_SESSIONS; i++) {
		adb_session *candidate = &state->sessions[i];
		bool available;

		flags = spinlock_lock_irqsave(&state->tx_lock);
		available = (!candidate->active || candidate->finished) &&
				    !candidate->reserved &&
				    !__atomic_load_n(&state->worker_timeout,
						     __ATOMIC_ACQUIRE);
		if (available)
			candidate->reserved = true;

		spinlock_unlock_irqrestore(&state->tx_lock, flags);
		if (!available)
			continue;
		adb_session_stop(candidate);
		if (candidate->worker ||
		    __atomic_load_n(&state->worker_timeout, __ATOMIC_ACQUIRE)) {
			flags = spinlock_lock_irqsave(&state->tx_lock);
			candidate->reserved = false;
			spinlock_unlock_irqrestore(&state->tx_lock, flags);
			continue;
		}
		session = candidate;
		break;
	}
	if (!session)
		return EBUSY;
	copy = malloc(strlen(destination) + 1U);
	if (!copy) {
		flags = spinlock_lock_irqsave(&state->tx_lock);
		session->reserved = false;
		spinlock_unlock_irqrestore(&state->tx_lock, flags);
		return ENOMEM;
	}
	memcpy(copy, destination, strlen(destination) + 1U);
	flags = spinlock_lock_irqsave(&state->tx_lock);
	if (!state->connected || !state->configured || state->transport_error) {
		session->reserved = false;
		spinlock_unlock_irqrestore(&state->tx_lock, flags);
		free(copy);
		return ESHUTDOWN;
	}
	memzero(session, sizeof(*session));
	session->state = state;
	session->local_id = state->next_local_id++;
	if (!state->next_local_id)
		state->next_local_id = 1;
	session->active = true;
	session->delayed_ack = state->delayed_ack;
	if (session->delayed_ack) {
		session->rx_window = adb_delayed_window_locked(state);
		if (!session->rx_window) {
			session->active = false;
			spinlock_unlock_irqrestore(&state->tx_lock, flags);
			free(copy);
			return EBUSY;
		}
		state->delayed_rx_committed += session->rx_window;
	}
	session->opening = true;
	session->destination = copy;
	spinlock_unlock_irqrestore(&state->tx_lock, flags);
	*result = session;
	return 0;
}

static int adb_reverse_start_connection(struct adb_reverse_connection *conn,
						const char *destination)
{
	adb_state *state = conn->state;
	adb_session *session;
	task *worker;
	int r;

	r = adb_reverse_alloc_session(state, destination, &session);
	if (r)
		return r;
	conn->session = session;
	worker = task_create_kernel_ex("adbd-reverse", adb_reverse_connection_worker,
					      conn, TASK_PRIORITY_DEFAULT, false);
	if (!worker) {
		adb_session_stop(session);
		return ENOMEM;
	}
	r = adb_set_shell_identity(worker);
	if (!r && !adb_shell_identity_valid(worker))
		r = EPERM;
	if (r) {
		task_free(worker);
		adb_session_stop(session);
		return r;
	}
	session->worker = worker;
	r = task_start(worker);
	if (r) {
		session->worker = NULL;
		task_free(worker);
		adb_session_stop(session);
		return r;
	}
	return 0;
}

static void adb_reverse_poll_release(poll_table *table)
{
	if (!table)
		return;
	poll_table_release(table);
	/* a growing table may have moved its arrays to single pages */
	kvfree(table->queues);
	kvfree(table->owners);
	kvfree(table->owner_get);
	kvfree(table->owner_put);
	kvfree(table->generations);
	kvfree(table->keys);
	kvfree(table->exclusive);
	memzero(table, sizeof(*table));
}

static int adb_reverse_poll_init(poll_table *table)
{
	const size_t capacity = 8;

	memzero(table, sizeof(*table));
	table->queues = zalloc(capacity * sizeof(*table->queues));
	table->owners = zalloc(capacity * sizeof(*table->owners));
	table->owner_get = zalloc(capacity * sizeof(*table->owner_get));
	table->owner_put = zalloc(capacity * sizeof(*table->owner_put));
	table->generations = zalloc(capacity * sizeof(*table->generations));
	table->keys = zalloc(capacity * sizeof(*table->keys));
	table->exclusive = zalloc(capacity * sizeof(*table->exclusive));
	table->capacity = capacity;
	table->growable = true;
	if (!table->queues || !table->owners || !table->owner_get ||
	    !table->owner_put || !table->generations || !table->keys ||
	    !table->exclusive) {
		adb_reverse_poll_release(table);
		return ENOMEM;
	}
	return 0;
}

static int adb_reverse_wait_listener(file *listener, file *shutdown_event)
{
	const uint32_t listener_ready = POLLIN | POLLERR | POLLHUP | POLLNVAL;
	const uint32_t shutdown_ready = POLLIN | POLLERR | POLLHUP | POLLNVAL;
	wait_queue_entry *entries = NULL;
	size_t entries_capacity = 0;
	poll_table table, verify;
	int r;

	for (;;) {
		uint32_t listener_events, shutdown_events;

		if ((r = adb_reverse_poll_init(&table)))
			break;
		listener_events = file_poll(listener, &table);
		shutdown_events = file_poll(shutdown_event, &table);
		if (shutdown_events & shutdown_ready) {
			r = ESHUTDOWN;
			adb_reverse_poll_release(&table);
			break;
		}
		if (listener_events & listener_ready) {
			r = 0;
			adb_reverse_poll_release(&table);
			break;
		}
		if (table.error) {
			r = table.error;
			adb_reverse_poll_release(&table);
			break;
		}
		if (!table.count) {
			r = EIO;
			adb_reverse_poll_release(&table);
			break;
		}
		if (table.count > entries_capacity) {
			wait_queue_entry *grown = kvrealloc(entries,
				entries_capacity * sizeof(*entries), table.capacity * sizeof(*entries));
			if (!grown) {
				r = ENOMEM;
				adb_reverse_poll_release(&table);
				break;
			}
			entries = grown;
			entries_capacity = table.capacity;
		}
		r = wait_queue_prepare_many(entries, table.queues, table.count,
					    0, false);
		if (r) {
			adb_reverse_poll_release(&table);
			break;
		}
		if ((r = adb_reverse_poll_init(&verify))) {
			wait_queue_cancel_prepared();
			adb_reverse_poll_release(&table);
			break;
		}
		listener_events = file_poll(listener, &verify);
		shutdown_events = file_poll(shutdown_event, &verify);
		bool stop = shutdown_events & shutdown_ready;
		bool ready = listener_events & listener_ready;
		bool changed = poll_table_sources_changed(&table) ||
			       !poll_table_same_sources(&table, &verify);
		if (stop || ready || verify.error || changed) {
			wait_queue_cancel_prepared();
			if (stop)
				r = ESHUTDOWN;
			else if (ready)
				r = 0;
			else if (verify.error)
				r = verify.error;
			adb_reverse_poll_release(&verify);
			adb_reverse_poll_release(&table);
			if (stop || ready || r)
				break;
			continue;
		}
		adb_reverse_poll_release(&verify);
		r = wait_queue_sleep_prepared();
		adb_reverse_poll_release(&table);
		if (r)
			break;
	}
	kvfree(entries);
	return r;
}

static int adb_reverse_listener_worker(void *argument)
{
	struct adb_reverse_rule *rule = argument;
	adb_state *state = rule->state;

	while (adb_reverse_rule_active(rule)) {
		file *stream = NULL;
		struct adb_reverse_connection *conn;
		char host[ADB_REVERSE_SPEC_SIZE];
		int r;

#ifdef CONFIG_SELFTEST
		__atomic_add_fetch(&rule->accept_attempts, 1, __ATOMIC_ACQ_REL);
		if (adb_reverse_test_accept_failures) {
			adb_reverse_test_accept_failures--;
			r = ENOMEM;
		} else
#endif
			r = socket_accept(socket_from_file(rule->listener),
					  SOCK_NONBLOCK, NULL, &stream);
		if (r == EAGAIN) {
			r = adb_reverse_wait_listener(rule->listener,
						     rule->shutdown_event);
			if (r == ESHUTDOWN)
				break;
			if (!r || r == EINTR)
				continue;
		}
		if (r) {
			file *listener = NULL;
			bool failed = false;

			(void)mutex_lock_uninterruptible(&state->reverse_lock);
			if (rule->active) {
				rule->active = false;
				listener = rule->listener;
				rule->listener = NULL;
				failed = true;
			}
			mutex_unlock(&state->reverse_lock);
			if (failed) {
				log_warn("ADB reverse listener failed: %s", strerror(r));
				(void)socket_shutdown(socket_from_file(listener),
						      SHUT_RDWR);
				file_unref(listener);
			}
			break;
		}
		(void)mutex_lock_uninterruptible(&state->reverse_lock);
		if (!rule->active || state->reverse_connections >=
			ADB_MAX_REVERSE_CONNECTIONS) {
			mutex_unlock(&state->reverse_lock);
			file_unref(stream);
			continue;
		}
		state->reverse_connections++;
		rule->connections++;
		memcpy(host, rule->host, sizeof(host));
		mutex_unlock(&state->reverse_lock);
		conn = zalloc(sizeof(*conn));
		if (!conn) {
			(void)mutex_lock_uninterruptible(&state->reverse_lock);
			state->reverse_connections--;
			rule->connections--;
			mutex_unlock(&state->reverse_lock);
			file_unref(stream);
			continue;
		}
		conn->state = state;
		conn->rule = rule;
		conn->stream = stream;
		r = adb_reverse_start_connection(conn, host);
		if (r) {
			adb_reverse_connection_done(conn);
			continue;
		}
	}
	return 0;
}

static void adb_reverse_stop_rule(struct adb_reverse_rule *rule)
{
	file *listener;
	file *shutdown_event;
	task *worker;

	if (!rule || !rule->state)
		return;
	(void)mutex_lock_uninterruptible(&rule->state->reverse_lock);
	if (!rule->active && !rule->worker) {
		mutex_unlock(&rule->state->reverse_lock);
		return;
	}
	rule->active = false;
	listener = file_ref(rule->listener);
	shutdown_event = file_ref(rule->shutdown_event);
	worker = rule->worker;
	mutex_unlock(&rule->state->reverse_lock);
	if (shutdown_event) {
		(void)eventfd_signal(shutdown_event, 1);
		file_unref(shutdown_event);
	}
	if (listener) {
		(void)socket_shutdown(socket_from_file(listener), SHUT_RDWR);
		file_unref(listener);
	}
	if (worker && !adb_worker_join(rule->state, worker,
				       "adbd-reverse-listener"))
		return;
	(void)mutex_lock_uninterruptible(&rule->state->reverse_lock);
	file_unref(rule->listener);
	file_unref(rule->shutdown_event);
	rule->listener = NULL;
	rule->shutdown_event = NULL;
	rule->worker = NULL;
	rule->device[0] = 0;
	rule->host[0] = 0;
	mutex_unlock(&rule->state->reverse_lock);
}

static task *adb_reverse_create_listener_worker(struct adb_reverse_rule *rule)
{
#ifdef CONFIG_SELFTEST
	if (adb_reverse_test_create_failures) {
		adb_reverse_test_create_failures--;
		return NULL;
	}
#endif
	return task_create_kernel_ex("adbd-reverse-listener",
				     adb_reverse_listener_worker, rule,
				     TASK_PRIORITY_DEFAULT, false);
}

static int adb_reverse_add(struct adb_state *state, const char *device,
				   const char *host, bool norebind)
{
	struct adb_reverse_rule *existing = NULL, *rule = NULL;
	file *shutdown_event = NULL;
	file *listener = NULL;
	task *worker;
	int r;

	r = adb_reverse_host_spec_valid(host);
	if (r)
		return r;
	adb_reverse_reap_stale(state);
	(void)mutex_lock_uninterruptible(&state->reverse_lock);
	for (unsigned int i = 0; i < ADB_MAX_REVERSE_RULES; i++) {
		if (state->reverse_rules[i].active &&
		    !strcmp(state->reverse_rules[i].device, device)) {
			existing = &state->reverse_rules[i];
			break;
		}
	}
	mutex_unlock(&state->reverse_lock);
	if (existing) {
		if (norebind)
			return EEXIST;
		(void)mutex_lock_uninterruptible(&state->reverse_lock);
		memcpy(existing->host, host, strlen(host) + 1U);
		mutex_unlock(&state->reverse_lock);
		return 0;
	}
	r = adb_reverse_make_listener(device, &listener);
	if (r)
		return r;
	shutdown_event = eventfd_file_new(0);
	if (!shutdown_event) {
		file_unref(listener);
		return ENOMEM;
	}
	(void)mutex_lock_uninterruptible(&state->reverse_lock);
	for (unsigned int i = 0; i < ADB_MAX_REVERSE_RULES; i++) {
		if (!state->reverse_rules[i].active &&
		    !state->reverse_rules[i].worker &&
		    !state->reverse_rules[i].connections) {
			rule = &state->reverse_rules[i];
			break;
		}
	}
	if (!rule) {
		mutex_unlock(&state->reverse_lock);
		file_unref(shutdown_event);
		file_unref(listener);
		return ENOSPC;
	}
	rule->state = state;
	memcpy(rule->device, device, strlen(device) + 1U);
	memcpy(rule->host, host, strlen(host) + 1U);
	rule->listener = listener;
	rule->shutdown_event = shutdown_event;
	rule->active = true;
	worker = adb_reverse_create_listener_worker(rule);
	if (!worker) {
		rule->active = false;
		rule->listener = NULL;
		rule->shutdown_event = NULL;
		mutex_unlock(&state->reverse_lock);
		file_unref(shutdown_event);
		file_unref(listener);
		return ENOMEM;
	}
	{
		enum adb_shell_identity_failure failure =
			ADB_SHELL_IDENTITY_FAIL_NONE;

#ifdef CONFIG_SELFTEST
		failure = adb_reverse_test_identity_failure;
		adb_reverse_test_identity_failure = ADB_SHELL_IDENTITY_FAIL_NONE;
#endif
		r = adb_set_shell_identity_with_failure(worker, failure);
	}
	if (!r && !adb_shell_identity_valid(worker))
		r = EPERM;
	if (r) {
		rule->active = false;
		rule->listener = NULL;
		rule->shutdown_event = NULL;
		mutex_unlock(&state->reverse_lock);
		task_free(worker);
		file_unref(listener);
		file_unref(shutdown_event);
		return r;
	}
	rule->worker = worker;
	mutex_unlock(&state->reverse_lock);
	r = task_start(worker);
	if (r) {
		(void)mutex_lock_uninterruptible(&state->reverse_lock);
		rule->active = false;
		rule->worker = NULL;
		rule->listener = NULL;
		rule->shutdown_event = NULL;
		mutex_unlock(&state->reverse_lock);
		task_free(worker);
		file_unref(shutdown_event);
		file_unref(listener);
	}
	return r;
}

static int adb_reverse_kill(struct adb_state *state, const char *device)
{
	struct adb_reverse_rule *rule = NULL;

	(void)mutex_lock_uninterruptible(&state->reverse_lock);
	for (unsigned int i = 0; i < ADB_MAX_REVERSE_RULES; i++)
		if (state->reverse_rules[i].active &&
		    !strcmp(state->reverse_rules[i].device, device)) {
			rule = &state->reverse_rules[i];
			break;
		}
	mutex_unlock(&state->reverse_lock);
	if (!rule)
		return ENOENT;
	adb_reverse_stop_rule(rule);
	return 0;
}

static int adb_reverse_list(adb_state *state, char *list, size_t size)
{
	size_t used = 0;
	char header[5];

	for (unsigned int i = 0; i < ADB_MAX_REVERSE_RULES; i++) {
		struct adb_reverse_rule *rule = &state->reverse_rules[i];
		int length;

		if (!rule->active)
			continue;
		length = snprintf(list + 4 + used, size - 4 - used,
				  "(reverse) %s %s\n", rule->device, rule->host);
		if (length < 0 || (size_t)length >= size - 4 - used)
			return -EOVERFLOW;
		used += (size_t)length;
	}
	snprintf(header, sizeof(header), "%04zx", used);
	memcpy(list, header, 4);
	return (int)(used + 4);
}

static int adb_reverse_reply(adb_session *session, int error)
{
	char response[128];
	const char *reason;
	size_t count;
	int length;

	if (!error)
		return adb_stream_write(session, "OKAY", 4);
	reason = strerror(error);
	count = MIN(strlen(reason), sizeof(response) - 9U);
	length = snprintf(response, sizeof(response), "FAIL%04zx%.*s",
			  count, (int)count, reason);
	if (length != (int)count + 8)
		return EIO;
	return adb_stream_write(session, response, (size_t)length);
}

static void adb_reverse_clear(adb_state *state)
{
	for (unsigned int i = 0; i < ADB_MAX_REVERSE_RULES; i++)
		adb_reverse_stop_rule(&state->reverse_rules[i]);
}

static void adb_reverse_reap_stale(adb_state *state)
{
	for (unsigned int i = 0; i < ADB_MAX_REVERSE_RULES; i++) {
		struct adb_reverse_rule *rule = &state->reverse_rules[i];
		bool stale;

		(void)mutex_lock_uninterruptible(&state->reverse_lock);
		stale = !rule->active && rule->worker;
		mutex_unlock(&state->reverse_lock);
		if (stale)
			adb_reverse_stop_rule(rule);
	}
}

static int adb_reverse_command(adb_session *session)
{
	adb_state *state = session->state;
	const char *command = session->destination + 8;
	char device[ADB_REVERSE_SPEC_SIZE], host[ADB_REVERSE_SPEC_SIZE];
	const char *separator;
	size_t length;
	bool norebind = false;

	if (!strcmp(command, "killforward-all")) {
		adb_reverse_clear(state);
		return 0;
	}
	if (!strncmp(command, "killforward:", 12)) {
		if (strlen(command + 12) >= sizeof(device))
			return EINVAL;
		return adb_reverse_kill(state, command + 12);
	}
	if (strncmp(command, "forward:", 8))
		return ENOTSUP;
	command += 8;
	if (!strncmp(command, "norebind:", 9)) {
		norebind = true;
		command += 9;
	}
	separator = strchr(command, ';');
	if (!separator || separator == command || !separator[1])
		return EINVAL;
	length = (size_t)(separator - command);
	if (length >= sizeof(device) || strlen(separator + 1) >= sizeof(host))
		return E2BIG;
	memcpy(device, command, length);
	device[length] = 0;
	memcpy(host, separator + 1, strlen(separator + 1) + 1U);
	return adb_reverse_add(state, device, host, norebind);
}

int adb_reverse_service(adb_session *session)
{
	adb_state *state = session->state;
	const size_t size = 5 + ADB_MAX_REVERSE_RULES * (2 * ADB_REVERSE_SPEC_SIZE + 12);
	char *list = NULL;
	int r, length = 0;

	r = mutex_lock_uninterruptible(&state->reverse_control);
	if (r)
		return r;
	if (adb_session_stopped(session)) {
		mutex_unlock(&state->reverse_control);
		return ESHUTDOWN;
	}
	if (!strcmp(session->destination + 8, "list-forward")) {
		list = malloc(size);
		length = list ? adb_reverse_list(state, list, size) : -ENOMEM;
		r = length < 0 ? -length : 0;
	} else {
		r = adb_reverse_command(session);
	}
	mutex_unlock(&state->reverse_control);
	r = length > 0 ? adb_stream_write(session, list, (size_t)length) :
			 adb_reverse_reply(session, r);
	free(list);
	return r;
}

void adb_reverse_init(adb_state *state)
{
	mutex_init(&state->reverse_lock, "adbd-reverse");
	mutex_init(&state->reverse_control, "adbd-reverse-control");
	for (unsigned int i = 0; i < ADB_MAX_REVERSE_RULES; i++)
		state->reverse_rules[i].state = state;
}

int adb_reverse_reset(adb_state *state)
{
	int r;

	if (!state)
		return EINVAL;
	r = mutex_lock_uninterruptible(&state->reverse_control);
	if (r)
		return r;
	adb_reverse_clear(state);
	mutex_unlock(&state->reverse_control);
	return 0;
}

#ifdef CONFIG_SELFTEST
static struct adb_reverse_rule *adb_reverse_test_find(adb_state *state,
						      const char *device)
{
	struct adb_reverse_rule *rule = NULL;

	(void)mutex_lock_uninterruptible(&state->reverse_lock);
	for (unsigned int i = 0; i < ADB_MAX_REVERSE_RULES; i++) {
		struct adb_reverse_rule *candidate = &state->reverse_rules[i];

		if ((candidate->active || candidate->worker) &&
		    !strcmp(candidate->device, device)) {
			rule = candidate;
			break;
		}
	}
	mutex_unlock(&state->reverse_lock);
	return rule;
}

static struct adb_reverse_rule *adb_reverse_test_slot(adb_state *state,
						      const char *device)
{
	struct adb_reverse_rule *rule = NULL;

	(void)mutex_lock_uninterruptible(&state->reverse_lock);
	for (unsigned int i = 0; i < ADB_MAX_REVERSE_RULES; i++) {
		struct adb_reverse_rule *candidate = &state->reverse_rules[i];

		if (!strcmp(candidate->device, device)) {
			rule = candidate;
			break;
		}
	}
	mutex_unlock(&state->reverse_lock);
	return rule;
}

int adb_reverse_test_setup_cleanup(adb_state *state)
{
	static const char device[] = "localabstract:adb-setup-cleanup";
	struct adb_reverse_rule *rule;
	int r;

	adb_reverse_test_create_failures = 1;
	r = adb_reverse_add(state, device, "tcp:1", false);
	rule = adb_reverse_test_slot(state, device);
	if (r != ENOMEM || !rule || rule->shutdown_event)
		return EIO;
	r = adb_reverse_add(state, device, "tcp:1", false);
	if (r)
		return r;
	adb_reverse_stop_rule(adb_reverse_test_find(state, device));

	adb_reverse_test_identity_failure = ADB_SHELL_IDENTITY_FAIL_SETGROUPS;
	r = adb_reverse_add(state, device, "tcp:1", false);
	rule = adb_reverse_test_slot(state, device);
	if (r != EIO || !rule || rule->shutdown_event)
		return EIO;
	r = adb_reverse_add(state, device, "tcp:1", false);
	if (r)
		return r;
	adb_reverse_stop_rule(adb_reverse_test_find(state, device));
	return 0;
}

int adb_reverse_test_spec_limits(adb_state *state)
{
	char device[ADB_REVERSE_SPEC_SIZE + 32U];
	char name[ADB_SOCKET_NAME_SIZE + 2U];
	int r;

	memset(name, 's', ADB_SOCKET_NAME_SIZE);
	name[ADB_SOCKET_NAME_SIZE] = 0;
	snprintf(device, sizeof(device), "%s%s", ADB_LOCAL_ABSTRACT, name);
	r = adb_reverse_add(state, device, "tcp:1", false);
	if (r)
		return r;
	adb_reverse_stop_rule(adb_reverse_test_find(state, device));
	memset(name, 't', ADB_SOCKET_NAME_SIZE + 1U);
	name[ADB_SOCKET_NAME_SIZE + 1U] = 0;
	snprintf(device, sizeof(device), "%s%s", ADB_LOCAL_ABSTRACT, name);
	r = adb_reverse_add(state, device, "tcp:1", false);
	if (!r) {
		adb_reverse_stop_rule(adb_reverse_test_find(state, device));
		return EINVAL;
	}
	return r == EINVAL || r == E2BIG ? 0 : r;
}

int adb_reverse_test_accept_error(adb_state *state)
{
	static const char device[] = "localabstract:adb-accept-error";
	struct adb_reverse_rule *rule;
	bool disabled = false;
	int r;

	adb_reverse_test_accept_failures = 1;
	r = adb_reverse_add(state, device, "tcp:1", false);
	if (r)
		return r;
	for (unsigned int i = 0; i < 1000U; i++) {
		rule = adb_reverse_test_find(state, device);
		if (rule) {
			(void)mutex_lock_uninterruptible(&state->reverse_lock);
			disabled = !rule->active;
			mutex_unlock(&state->reverse_lock);
		}
		if (disabled)
			break;
		task_msleep(1);
	}
	adb_reverse_stop_rule(adb_reverse_test_find(state, device));
	return disabled ? 0 : ETIMEDOUT;
}

int adb_reverse_test_idle_cpu(adb_state *state)
{
	static const char device[] = "localabstract:adb-idle-cpu";
	struct adb_reverse_rule *rule;
	uint64_t before, after;
	task *worker;
	int r;

	r = adb_reverse_add(state, device, "tcp:1", false);
	if (r)
		return r;
	rule = adb_reverse_test_find(state, device);
	worker = rule ? rule->worker : NULL;
	if (!worker) {
		r = EIO;
		goto out;
	}
	before = task_runtime_milliseconds(worker);
	task_msleep(400);
	after = task_runtime_milliseconds(worker);
	r = after - before > 100U ? EBUSY : 0;
out:
	adb_reverse_stop_rule(rule);
	return r;
}

int adb_reverse_test_idle_wait(adb_state *state)
{
	static const char device[] = "localabstract:adb-idle-wait";
	struct adb_reverse_rule *rule;
	uint64_t start, stop;
	unsigned int attempts;
	task *worker;
	bool sleeping = false, timed = false;
	int r;

	r = adb_reverse_add(state, device, "tcp:1", false);
	if (r)
		return r;
	rule = adb_reverse_test_find(state, device);
	worker = rule ? rule->worker : NULL;
	if (!worker) {
		r = EIO;
		goto out;
	}
	for (unsigned int i = 0; i < 200U; i++) {
		sched_lock_acquire();
		sleeping = worker->state == TASK_SLEEP;
		timed = sleeping && worker->wake_at;
		sched_lock_release();
		if (sleeping)
			break;
		task_msleep(1);
	}
	attempts = __atomic_load_n(&rule->accept_attempts, __ATOMIC_ACQUIRE);
	task_msleep(250);
	if (!sleeping || timed ||
	    attempts != __atomic_load_n(&rule->accept_attempts,
					__ATOMIC_ACQUIRE)) {
		r = EBUSY;
		goto out;
	}
	start = timer_read_milliseconds();
	adb_reverse_stop_rule(rule);
	stop = timer_read_milliseconds();
	r = stop - start > 200U ? ETIMEDOUT : 0;
	return r;
out:
	adb_reverse_stop_rule(rule);
	return r;
}

int adb_reverse_test_shutdown_event(adb_state *state)
{
	static const char device[] = "localabstract:adb-shutdown-event";
	struct adb_reverse_rule *rule;
	uint64_t start, stop;
	task *worker;
	bool exited = false, released, sleeping = false;
	int r;

	r = adb_reverse_add(state, device, "tcp:1", false);
	if (r)
		return r;
	rule = adb_reverse_test_find(state, device);
	worker = rule ? rule->worker : NULL;
	if (!worker) {
		r = EIO;
		goto out;
	}
	for (unsigned int i = 0; i < 200U; i++) {
		sched_lock_acquire();
		sleeping = worker->state == TASK_SLEEP && !worker->wake_at;
		sched_lock_release();
		if (sleeping)
			break;
		task_msleep(1);
	}
	if (!sleeping) {
		r = EBUSY;
		goto out;
	}
	if ((r = eventfd_signal(rule->shutdown_event, 1)))
		goto out;
	for (unsigned int i = 0; i < 200U; i++) {
		sched_lock_acquire();
		exited = (worker->state == TASK_ZOMBIE ||
			  worker->state == TASK_DEAD) && !worker->oncpu;
		sched_lock_release();
		if (exited)
			break;
		task_msleep(1);
	}
	start = timer_read_milliseconds();
	adb_reverse_stop_rule(rule);
	stop = timer_read_milliseconds();
	(void)mutex_lock_uninterruptible(&state->reverse_lock);
	released = !rule->active && !rule->worker && !rule->listener &&
		   !rule->shutdown_event && !rule->connections &&
		   !state->reverse_connections;
	mutex_unlock(&state->reverse_lock);
	if (!exited)
		return ETIMEDOUT;
	if (stop - start > 200U)
		return ETIMEDOUT;
	return released && !__atomic_load_n(&state->worker_timeout,
					    __ATOMIC_ACQUIRE) ? 0 : EBUSY;
out:
	adb_reverse_stop_rule(rule);
	return r;
}

/* A local socket that nobody reads does not hold a stream the host has closed. */
static int adb_reverse_test_stall(adb_state *state, adb_session *s, adb_message *message)
{
	unsigned int saved = adb_drain_stall_ms;
	uint8_t *data = zalloc(ADB_MAX_PAYLOAD);
	file *local = NULL, *peer = NULL;
	int r;

	if (!data)
		return ENOMEM;
	message->command = usb_cpu_to_le32(ADB_COMMAND_WRTE);
	r = adb_protocol_receive(state, message, data, ADB_MAX_PAYLOAD);
	free(data);
	if (!r)
		r = socket_pair_files(AF_UNIX, SOCK_STREAM | SOCK_NONBLOCK, 0, &local, &peer);
	if (r)
		return r;
	adb_drain_stall_ms = 200;
	r = adb_bridge_stream(s, local);
	adb_drain_stall_ms = saved;
	file_unref(local);
	file_unref(peer);
	return r == ETIMEDOUT ? 0 : r ? r : EIO;
}

/* What the host sent right before its close still reaches the local socket. */
static int adb_reverse_test_close(adb_state *state, adb_session *s, adb_message *message)
{
	file *local = NULL, *peer = NULL;
	char output[8];
	size_t got = 0;
	int r;

	message->command = usb_cpu_to_le32(ADB_COMMAND_WRTE);
	r = adb_protocol_receive(state, message, "last", 4);
	message->command = usb_cpu_to_le32(ADB_COMMAND_CLSE);
	if (!r)
		r = adb_protocol_receive(state, message, NULL, 0);
	if (!r)
		r = socket_pair_files(AF_UNIX, SOCK_STREAM | SOCK_NONBLOCK, 0, &local, &peer);
	if (r)
		return r;
	r = adb_bridge_stream(s, local);
	if (!r)
		r = file_read(peer, output, sizeof(output), &got);
	if (!r && (got != 4 || memcmp(output, "last", 4)))
		r = EIO;
	file_unref(local);
	file_unref(peer);
	return r ? r : adb_reverse_test_stall(state, s, message);
}

int adb_reverse_test_delayed_session(adb_state *state)
{
	uint32_t credit = usb_cpu_to_le32(ADB_DELAYED_ACK_HOST_INITIAL);
	size_t committed = state->delayed_rx_committed, first = 0, second = 0;
	char output[8];
	adb_session *s;
	int r = adb_reverse_alloc_session(state, "tcp:1", &s);
	if (r)
		return r;
	adb_message message = {
		.command = usb_cpu_to_le32(ADB_COMMAND_OKAY),
		.arg0 = usb_cpu_to_le32(7),
		.arg1 = usb_cpu_to_le32(s->local_id),
	};
	bool active = state->tx_active;
	unsigned int queued = state->tx_count;

	/* Keep the request in the queue instead of handing it to the transport. */
	state->tx_active = true;
	r = adb_reverse_send_open(s);
	if (!r) {
		adb_tx_frame *frame = &state->tx_frames[(state->tx_head + queued) %
							ADB_TX_QUEUE_DEPTH];

		if (state->tx_count != queued + 1U ||
		    usb_get_le32(&frame->message.command) != ADB_COMMAND_OPEN ||
		    usb_get_le32(&frame->message.arg0) != s->local_id ||
		    usb_get_le32(&frame->message.arg1) != s->rx_window)
			r = EIO;
	}
	state->tx_count = queued;
	state->tx_active = active;
	if (!r)
		r = adb_protocol_receive(state, &message, &credit, sizeof(credit));
	if (!r && (s->opening || s->remote_id != 7 || !s->rx_window ||
		   state->delayed_rx_committed != committed + s->rx_window ||
		   s->tx_credit != ADB_DELAYED_ACK_INITIAL))
		r = EIO;
	message.command = usb_cpu_to_le32(ADB_COMMAND_WRTE);
	if (!r)
		r = adb_protocol_receive(state, &message, "ab", 2);
	if (!r)
		r = adb_protocol_receive(state, &message, "cd", 2);
	if (!r)
		r = adb_stream_read(s, output, sizeof(output), &first, false);
	if (!r)
		r = adb_stream_read(s, output + first, sizeof(output) - first,
				    &second, false);
	if (!r && (first + second != 4 || memcmp(output, "abcd", 4)))
		r = EIO;
	if (!r)
		r = adb_reverse_test_close(state, s, &message);
	adb_session_stop(s);
	return r ? r : state->delayed_rx_committed == committed ? 0 : EBUSY;
}
#endif
