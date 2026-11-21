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
#include <kernel/net/socket.h>
#include <kernel/task/handoff.h>
#include <netinet/in.h>
#include <sys/socket.h>
#include <sys/un.h>

struct adb_reverse_connection {
	adb_state *state;
	struct adb_reverse_rule *rule;
	file *stream;
	adb_session *session;
};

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
		in.sin_port = htons((uint16_t)port);
		*domain = AF_INET;
		*protocol = IPPROTO_TCP;
		address->length = sizeof(in);
		memcpy(address->data, &in, sizeof(in));
		return 0;
	}
	if (strncmp(spec, "localabstract:", 15))
		return ENOTSUP;
	value = spec + 15;
	length = strlen(value);
	if (!length || length > UNIX_PATH_MAX - 1U)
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
	if (!strncmp(spec, "localreserved:", 14))
		return ENOTSUP;
	if (strncmp(spec, "tcp:", 4) &&
	    strncmp(spec, "localabstract:", 15) &&
	    strncmp(spec, "localfilesystem:", 17))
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

static int adb_reverse_connection_worker(void *argument)
{
	struct adb_reverse_connection *conn = argument;
	adb_session *s = conn->session;
	adb_state *state = conn->state;
	uintn_t flags;
	int r = 0;

	flags = spinlock_lock_irqsave(&state->tx_lock);
	while (s->opening && !s->stopped && state->configured &&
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
				    !candidate->reserved;
		if (available)
			candidate->reserved = true;

		spinlock_unlock_irqrestore(&state->tx_lock, flags);
		if (!available)
			continue;
		adb_session_stop(candidate);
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
	memzero(session, sizeof(*session));
	session->state = state;
	session->local_id = state->next_local_id++;
	if (!state->next_local_id)
		state->next_local_id = 1;
	session->active = true;
	session->opening = true;
	session->destination = copy;
	*result = session;
	return 0;
}

static int adb_reverse_start_connection(struct adb_reverse_connection *conn,
						const char *destination)
{
	adb_state *state = conn->state;
	adb_session *session;
	task *worker;
	size_t length = strlen(destination) + 1U;
	int r;

	r = adb_reverse_alloc_session(state, destination, &session);
	if (r)
		return r;
	conn->session = session;
	worker = task_create_kernel_ex("adbd-reverse", adb_reverse_connection_worker,
					      conn, TASK_PRIORITY_DEFAULT, false);
	if (!worker) {
		session->active = false;
		free(session->destination);
		session->destination = NULL;
		return ENOMEM;
	}
	session->worker = worker;
	r = adb_queue_message(state, ADB_COMMAND_OPEN, session->local_id, 0,
				      destination, length);
	if (r) {
		session->stopped = true;
		session->worker = NULL;
		task_free(worker);
		adb_session_stop(session);
		return r;
	}
	r = task_start(worker);
	if (r) {
		session->stopped = true;
		session->worker = NULL;
		task_free(worker);
		adb_session_stop(session);
		return r;
	}
	return 0;
}

static int adb_reverse_listener_worker(void *argument)
{
	struct adb_reverse_rule *rule = argument;
	adb_state *state = rule->state;

	while (adb_reverse_rule_active(rule)) {
		file *stream = NULL;
		struct adb_reverse_connection *conn;
		int r;

		r = socket_accept(socket_from_file(rule->listener), 0, NULL, &stream);
		if (r) {
			if (adb_reverse_rule_active(rule))
				log_warn("ADB reverse listener failed: %s", strerror(r));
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
		r = adb_reverse_start_connection(conn, rule->host);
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
	worker = rule->worker;
	mutex_unlock(&rule->state->reverse_lock);
	if (listener) {
		(void)socket_shutdown(socket_from_file(listener), SHUT_RDWR);
		file_unref(listener);
	}
	if (worker)
		(void)task_join(worker, NULL);
	(void)mutex_lock_uninterruptible(&rule->state->reverse_lock);
	file_unref(rule->listener);
	rule->listener = NULL;
	rule->worker = NULL;
	rule->device[0] = 0;
	rule->host[0] = 0;
	mutex_unlock(&rule->state->reverse_lock);
}

static int adb_reverse_add(struct adb_state *state, const char *device,
				   const char *host, bool norebind)
{
	struct adb_reverse_rule *existing = NULL, *rule = NULL;
	file *listener = NULL;
	task *worker;
	int r;

	r = adb_reverse_host_spec_valid(host);
	if (r)
		return r;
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
		if (norebind) {
			file_unref(listener);
			return EEXIST;
		}
		adb_reverse_stop_rule(existing);
	}
	r = adb_reverse_make_listener(device, &listener);
	if (r)
		return r;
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
		file_unref(listener);
		return ENOSPC;
	}
	rule->state = state;
	memcpy(rule->device, device, strlen(device) + 1U);
	memcpy(rule->host, host, strlen(host) + 1U);
	rule->listener = listener;
	rule->active = true;
	worker = task_create_kernel_ex("adbd-reverse-listener",
					       adb_reverse_listener_worker, rule,
					       TASK_PRIORITY_DEFAULT, false);
	if (!worker) {
		rule->active = false;
		rule->listener = NULL;
		mutex_unlock(&state->reverse_lock);
		file_unref(listener);
		return ENOMEM;
	}
	rule->worker = worker;
	mutex_unlock(&state->reverse_lock);
	r = task_start(worker);
	if (r) {
		(void)mutex_lock_uninterruptible(&state->reverse_lock);
		rule->active = false;
		rule->worker = NULL;
		mutex_unlock(&state->reverse_lock);
		task_free(worker);
		file_unref(listener);
		(void)mutex_lock_uninterruptible(&state->reverse_lock);
		rule->listener = NULL;
		mutex_unlock(&state->reverse_lock);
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

static int adb_reverse_list(struct adb_state *state, adb_session *session)
{
	char list[ADB_MAX_REVERSE_RULES * ADB_REVERSE_SPEC_SIZE * 2];
	size_t used = 0;
	int r = 0;

	(void)mutex_lock_uninterruptible(&state->reverse_lock);
	for (unsigned int i = 0; i < ADB_MAX_REVERSE_RULES; i++) {
		struct adb_reverse_rule *rule = &state->reverse_rules[i];
		int length;

		if (!rule->active)
			continue;
		length = snprintf(list + used, sizeof(list) - used, "%s %s\n",
				  rule->device, rule->host);
		if (length < 0 || (size_t)length >= sizeof(list) - used) {
			r = EOVERFLOW;
			break;
		}
		used += (size_t)length;
	}
	mutex_unlock(&state->reverse_lock);
	if (r || !used)
		return r;
	return adb_stream_write(session, list, used);
}

static int adb_reverse_reply(adb_session *session, int error)
{
	char response[128];
	int length;

	length = snprintf(response, sizeof(response), "%s%s\n",
			 error ? "FAIL: " : "OKAY", error ? strerror(error) : "");
	if (length < 0)
		return EIO;
	return adb_stream_write(session, response, (size_t)length);
}

int adb_reverse_service(adb_session *session)
{
	adb_state *state = session->state;
	const char *command = session->destination + 8;
	char device[ADB_REVERSE_SPEC_SIZE], host[ADB_REVERSE_SPEC_SIZE];
	const char *separator;
	size_t length;
	bool norebind = false;
	int r;

	if (!strcmp(command, "list-forward"))
		return adb_reverse_list(state, session);
	if (!strcmp(command, "killforward-all")) {
		(void)adb_reverse_reset(state);
		return adb_reverse_reply(session, 0);
	}
	if (!strncmp(command, "killforward:", 12)) {
		if (strlen(command + 12) >= sizeof(device))
			return adb_reverse_reply(session, EINVAL);
		memcpy(device, command + 12, strlen(command + 12) + 1U);
		r = adb_reverse_kill(state, device);
		return adb_reverse_reply(session, r);
	}
	if (strncmp(command, "forward:", 8))
		return adb_reverse_reply(session, ENOTSUP);
	command += 8;
	if (!strncmp(command, "norebind:", 9)) {
		norebind = true;
		command += 9;
	}
	separator = strchr(command, ';');
	if (!separator || separator == command || !separator[1])
		return adb_reverse_reply(session, EINVAL);
	length = (size_t)(separator - command);
	if (length >= sizeof(device) || strlen(separator + 1) >= sizeof(host))
		return adb_reverse_reply(session, E2BIG);
	memcpy(device, command, length);
	device[length] = 0;
	memcpy(host, separator + 1, strlen(separator + 1) + 1U);
	r = adb_reverse_add(state, device, host, norebind);
	return adb_reverse_reply(session, r);
}

int adb_reverse_reset(adb_state *state)
{
	if (!state)
		return EINVAL;
	for (unsigned int i = 0; i < ADB_MAX_REVERSE_RULES; i++)
		adb_reverse_stop_rule(&state->reverse_rules[i]);
	return 0;
}
