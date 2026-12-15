// SPDX-License-Identifier: LGPL-3.0-or-later
#include "bus.h"
#include <errno.h>
#include <limits.h>
#include <stdlib.h>
#include <stdio.h>
#include <string.h>
#include <time.h>
#include <unistd.h>

uint64_t vmmgr_now_ns(void)
{
	struct timespec now;

	clock_gettime(CLOCK_MONOTONIC, &now);
	return (uint64_t)now.tv_sec * 1000000000 + now.tv_nsec;
}

static int cancel(int bus, ipcbus_call *call, const ipcbus_message *msg,
		  void *data)
{
	struct vmmgr_operation *op = data;
	int64_t epoch, instance;

	(void)bus;
	(void)call;
	if (msg->uid != op->uid ||
	    !vmmgr_allowed(&op->server->manager, msg->uid))
		return -EACCES;
	if (ipcbus_view_count(msg->value) != 2 ||
	    !ipcbus_view_int(ipcbus_view_get(msg->value, "epoch"), &epoch) ||
	    !ipcbus_view_int(ipcbus_view_get(msg->value, "instance"),
			     &instance))
		return -EINVAL;
	if ((uint64_t)epoch != op->server->manager.epoch ||
	    (uint64_t)instance != op->instance)
		return -ESTALE;
	/* Execution is synchronous; dispatch cannot abandon fenced teardown. */
	return -EALREADY;
}

static int publish(struct vmmgr_operation *op)
{
	ipcbus_value *status = vmmgr_args();
	ipcbus_value *error = op->done && op->error ? vmmgr_args() :
						      ipcbus_value_null();

	vmmgr_int(status, "epoch", op->server->manager.epoch);
	vmmgr_int(status, "instance", op->instance);
	vmmgr_int(status, "revision", op->done ? 2 : 1);
	vmmgr_string(status, "state",
		     !op->done || op->error == EAGAIN ? "pending" :
		     op->error ? "failed" :
				 "committed");
	ipcbus_value_set(status, "result", ipcbus_value_null());
	if (op->done && op->error) {
		vmmgr_string(error, "stage", op->method);
		vmmgr_int(error, "errno", op->error);
		vmmgr_string(error, "message", "VM operation failed");
	}
	ipcbus_value_set(status, "error", error);
	int rc = ipcbus_property_set(op->status, status);

	ipcbus_value_free(status);
	return rc < 0 ? errno : 0;
}

static void close_operation(struct vmmgr_operation *op)
{
	if (op->waiting)
		ipcbus_reply(op->waiting, -ECANCELED, NULL);
	if (op->instance && op->error == EAGAIN && !strcmp(op->method, "Create"))
		vmmgr_destroy(&op->server->manager, op->uid,
			      op->server->manager.epoch, op->instance);
	if (op->lease)
		vmmgr_lease_release(op->server, op->lease);
	if (op->status >= 0)
		ipcbus_close(op->status);
	if (op->cancel >= 0)
		ipcbus_close(op->cancel);
	if (op->image >= 0)
		close(op->image);
	free(op->arguments);
	memset(op, 0, sizeof(*op));
}

int vmmgr_operation_begin(struct vmmgr_server *s, const ipcbus_message *msg,
			  const char *method, uint64_t instance,
			  const void *arguments, size_t size,
			  struct vmmgr_operation **operation)
{
	const char *request = ipcbus_view_string(
		ipcbus_view_get(msg->value, "request"), NULL);
	struct vmmgr_operation *slot = NULL;
	unsigned int uid_count = 0;
	char path[192];

	vmmgr_operations_prune(s);
	for (unsigned int i = 0; i < VMMGR_HISTORY; i++) {
		struct vmmgr_operation *op = &s->operations[i];

		if (!op->id) {
			if (!slot)
				slot = op;
			continue;
		}
		if (op->uid != msg->uid)
			continue;
		uid_count++;
		if (op->connection == msg->bus &&
		    !strcmp(op->request, request)) {
			if (strcmp(op->method, method) ||
			    op->arguments_size != size ||
			    memcmp(op->arguments, arguments, size) ||
			    (instance && instance != op->instance))
				return EEXIST;
			*operation = op;
			return EALREADY;
		}
	}
	if (!slot || uid_count >= VMMGR_HISTORY_PER_UID ||
	    s->next_operation == INT64_MAX)
		return ENOSPC;
	*slot = (struct vmmgr_operation){
		.server = s,
		.uid = msg->uid,
		.connection = msg->bus,
		.id = ++s->next_operation,
		.instance = instance,
		.status = -1,
		.cancel = -1,
		.image = -1,
	};
	slot->arguments = malloc(size);
	if (!slot->arguments) {
		memset(slot, 0, sizeof(*slot));
		return ENOMEM;
	}
	memcpy(slot->arguments, arguments, size);
	slot->arguments_size = size;
	strcpy(slot->request, request);
	strcpy(slot->method, method);
	snprintf(path, sizeof(path), "%s/operations/%llu", s->path,
		 (unsigned long long)slot->id);
	slot->status = ipcbus_create_property(
		s->bus, path, "Status", IPCBUS_PROP_READONLY, NULL, NULL, NULL);
	int error = slot->status < 0 ? errno : 0;

	if (!error && vmmgr_private_acl(slot->status, msg->uid, 4) < 0)
		error = errno;
	if (!error) {
		slot->cancel = ipcbus_create_method(s->bus, path, "Cancel",
						    cancel, slot);
		if (slot->cancel < 0 ||
		    ipcbus_chmod(slot->cancel, 0700) < 0 ||
		    vmmgr_private_acl(slot->cancel, msg->uid, 1) < 0)
			error = errno;
	}
	if (!error)
		error = publish(slot);
	if (error) {
		close_operation(slot);
		return error;
	}
	*operation = slot;
	return 0;
}

void vmmgr_operation_finish(struct vmmgr_operation *op, uint64_t instance,
			    int error)
{
	op->instance = instance;
	op->error = error;
	op->done = true;
	op->completed_ns = vmmgr_now_ns();
	if (instance)
		snprintf(op->vm, sizeof(op->vm), "%s/vms/%llu",
			 op->server->path, (unsigned long long)instance);
	(void)publish(op);
	/* A pending Create may still need its image when its lease retries. */
	if (op->image >= 0 &&
	    (error != EAGAIN || strcmp(op->method, "Create") ||
	     (!instance && !op->lease))) {
		close(op->image);
		op->image = -1;
	}
}

static int operation_reply(struct vmmgr_operation *op, ipcbus_call *call,
			   bool create, int status)
{
	ipcbus_value *result = vmmgr_args();
	char path[192];

	vmmgr_int(result, "epoch", op->server->manager.epoch);
	vmmgr_int(result, "instance", op->instance);
	if (create)
		ipcbus_value_set(result, "vm",
				 *op->vm ? ipcbus_value_string(op->vm) :
					   ipcbus_value_null());
	snprintf(path, sizeof(path), "%s/operations/%llu", op->server->path,
		 (unsigned long long)op->id);
	vmmgr_string(result, "operation", path);
	int rc = ipcbus_reply(call, status, result);

	ipcbus_value_free(result);
	return rc < 0 ? -errno : 0;
}

int vmmgr_operation_reply(struct vmmgr_operation *op, ipcbus_call *call,
			  bool create)
{
	return operation_reply(op, call, create, -op->error);
}

int vmmgr_operation_find(struct vmmgr_server *s, const ipcbus_message *msg,
			 ipcbus_call *call)
{
	const char *request = ipcbus_view_string(
		ipcbus_view_get(msg->value, "request"), NULL);

	for (unsigned int i = 0; i < VMMGR_HISTORY; i++) {
		struct vmmgr_operation *op = &s->operations[i];

		if (op->id && op->uid == msg->uid &&
		    op->connection == msg->bus &&
		    !strcmp(op->request, request) &&
		    (!op->done ||
		     vmmgr_now_ns() - op->completed_ns < UINT64_C(60000000000)))
			return operation_reply(op, call, true, 0);
	}
	return -ENOENT;
}

void vmmgr_operations_prune(struct vmmgr_server *server)
{
	uint64_t now = vmmgr_now_ns();

	for (unsigned int i = 0; i < VMMGR_HISTORY; i++) {
		struct vmmgr_operation *op = &server->operations[i];

		if (op->id && op->done && !op->waiting &&
		    now - op->completed_ns >= UINT64_C(60000000000))
			close_operation(op);
	}
}

int vmmgr_poll_timeout(struct vmmgr_server *server)
{
	uint64_t next = UINT64_MAX, now = vmmgr_now_ns();
	bool deferred = false;

	for (unsigned int i = 0; i < VMMGR_MAX_VMS; i++) {
		struct vmmgr_worker *worker = &server->workers[i];
		bool retained = false;

		if (!worker->lease || !worker->dead)
			continue;
		for (unsigned int j = 0; j < VMMGR_MAX_VMS; j++) {
			struct vmmgr_vm *vm = &server->manager.vms[j];

			if (vm->state == VMMGR_EMPTY ||
			    vm->creator.process != worker->lease)
				continue;
			retained = true;
			if (!vm->busy && vm->state != VMMGR_QUARANTINED)
				return 0;
			deferred = true;
		}
		if (!retained)
			return 0;
	}
	for (unsigned int i = 0; i < VMMGR_HISTORY; i++) {
		struct vmmgr_operation *op = &server->operations[i];
		struct vmmgr_binding *binding = &server->bindings[i];
		uint64_t expires = op->completed_ns + UINT64_C(60000000000);

		if (op->id && op->done && expires < next)
			next = expires;
		if (op->waiting && op->resume_deadline_ns &&
		    op->resume_deadline_ns < next)
			next = op->resume_deadline_ns;
		if (binding->destroyed && binding->expires_ns < next)
			next = binding->expires_ns;
	}
	if (deferred && next == UINT64_MAX)
		return -1;
	if (next == UINT64_MAX)
		return -1;
	if (next <= now)
		return 0;
	return (next - now + 999999) / 1000000;
}

void vmmgr_operations_close(struct vmmgr_server *server)
{
	for (unsigned int i = 0; i < VMMGR_HISTORY; i++)
		if (server->operations[i].id)
			close_operation(&server->operations[i]);
}
