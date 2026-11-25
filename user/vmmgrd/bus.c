// SPDX-License-Identifier: LGPL-3.0-or-later
#include "bus.h"
#include <errno.h>
#include <limits.h>
#include <linux/posix_acl_xattr.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>
#include <sys/stat.h>
#include <fcntl.h>
#include <time.h>

static bool keys(ipcbus_view v, const char *const *allowed, size_t count)
{
	if (ipcbus_view_type(v) != IPCBUS_TYPE_MAP ||
	    ipcbus_view_size(v) > 32768)
		return false;
	for (size_t i = 0; i < ipcbus_view_count(v); i++) {
		const char *key = ipcbus_view_key_at(v, i, NULL);
		bool found = false;

		for (size_t j = 0; j < count; j++)
			if (!strcmp(key, allowed[j]))
				found = true;
		if (!found)
			return false;
	}
	return true;
}

static void put_int(ipcbus_writer *w, const char *key, uint64_t value)
{
	ipcbus_write_key(w, key);
	ipcbus_write_int(w, value);
}

static void put_string(ipcbus_writer *w, const char *key, const char *value)
{
	ipcbus_write_key(w, key);
	ipcbus_write_string(w, value);
}

static int reply(ipcbus_call *call, ipcbus_writer *w)
{
	int result = ipcbus_reply_writer(call, 0, w);
	int error = errno;

	ipcbus_writer_fini(w);
	return result < 0 ? -error : 0;
}

static bool request_id(ipcbus_view v)
{
	size_t len;
	const char *s = ipcbus_view_string(v, &len);

	if (!s || !len || len > 64)
		return false;
	for (size_t i = 0; i < len; i++)
		if ((unsigned char)s[i] < 33 || (unsigned char)s[i] > 126)
			return false;
	return true;
}

struct create_arguments {
	struct vmmgr_request config;
	uint64_t identity[3];
	char path[192], member[64];
};

static int retryable_fd_error(int error)
{
	return error == EMFILE || error == ENFILE ? EAGAIN : error;
}

static int operation_fd_headroom(struct vmmgr_server *server,
				 unsigned int needed)
{
	int reserved[VMMGR_CREATE_FD_RESERVE];
	unsigned int count = 0;

#ifdef CONFIG_SELFTEST
	if (server->test_fd_headroom_fail) {
		server->test_fd_headroom_fail = false;
		return EAGAIN;
	}
#endif

	if (needed > ARRAY_SIZE(reserved))
		return EINVAL;
	for (; count < needed; count++) {
		reserved[count] = fcntl(server->bus, F_DUPFD_CLOEXEC, 3);
		if (reserved[count] < 0) {
			int error = retryable_fd_error(errno);

			while (count)
				close(reserved[--count]);
			return error;
		}
	}
	while (count)
		close(reserved[--count]);
	return 0;
}

void vmmgr_creates_resume(struct vmmgr_server *server)
{
	vmmgr_operations_prune(server);
	vmmgr_bindings_prune(server);
	for (unsigned int i = 0; i < VMMGR_HISTORY; i++) {
		struct vmmgr_operation *op = &server->operations[i];
		struct vmmgr_worker *worker = NULL;

		if (!op->waiting)
			continue;
		for (unsigned int j = 0; j < VMMGR_MAX_VMS; j++)
			if (server->workers[j].lease == op->lease)
				worker = &server->workers[j];
		bool expired = op->resume_deadline_ns &&
			       vmmgr_now_ns() >= op->resume_deadline_ns;
		int error = EAGAIN;

		if (!expired) {
			error = worker ? ipcbus_death_status(worker->link) : ESRCH;
#ifdef CONFIG_SELFTEST
			if (server->test_force_owner_live && worker)
				error = 0;
#endif
		}

		if (error == EINPROGRESS)
			continue;
		uint64_t instance = op->instance;

		if (error == ESRCH && !instance)
			error = EACCES;
		/* A deferred Create must recheck its full setup budget before it
		 * enters prepare/publish.  The initial admission check cannot
		 * account for other Creates that resume in the same dispatch. */
		if (!error && op->resumes >= VMMGR_CREATE_RESUME_LIMIT) {
			error = EAGAIN;
		} else if (!error) {
			op->resumes++;
			error = operation_fd_headroom(server, VMMGR_CREATE_FD_RESERVE);
			if (!error && instance) {
				error = vmmgr_recheck(&server->manager, op->uid,
						      server->manager.epoch, instance);
			} else if (!error) {
				struct create_arguments *args = op->arguments;
				struct vmmgr_caller caller = {
					.uid = op->uid, .process = op->lease,
					.connection = op->connection,
					.initial_userns = true,
				};

				args->config.image_fd = op->image;
				error = vmmgr_create(&server->manager, &caller,
						     &args->config, &instance);
				args->config.image_fd = -1;
			}
		}
		if (error == EAGAIN || error == EINPROGRESS) {
			op->instance = instance;
			if (!expired && worker &&
			    worker->lease == op->lease &&
			    ipcbus_death_status(worker->link) == EINPROGRESS)
				continue;
			error = EAGAIN;
			/* A failed Create may have completed cleanup and cleared its slot. */
			if (!instance && worker && worker->lease != op->lease)
				op->lease = 0;
		} else if (error && instance) {
			if (error == ESRCH)
				vmmgr_revoke(&server->manager, op->lease, 0);
			if (vmmgr_get(&server->manager, op->uid,
				      server->manager.epoch, instance, NULL) == ENOENT)
				instance = 0;
		}
		if (error && error != EAGAIN && !instance) {
			vmmgr_lease_release(server, op->lease);
			op->lease = 0;
		}
		vmmgr_operation_finish(op, instance, error);
		ipcbus_call *waiting = op->waiting;

		op->waiting = NULL;
		int reply_error = vmmgr_operation_reply(op, waiting, true);

		if (reply_error && !error && instance)
			vmmgr_destroy(&server->manager, op->uid,
				      server->manager.epoch, instance);
	}
}

static int create_vm(struct vmmgr_server *server, ipcbus_call *call,
		     const ipcbus_message *msg, struct create_arguments *args)
{
	struct vmmgr_worker *worker = NULL;
	struct vmmgr_caller caller;
	struct vmmgr_operation *operation;
	struct stat image;
	int error = vmmgr_parse_create(server, msg, &args->config);

	if (error)
		return -retryable_fd_error(error);
	int image_fd = args->config.image_fd;

	if (fstat(image_fd, &image) < 0)
		return -retryable_fd_error(errno);
	args->config.image_fd = -1;
	args->identity[0] = image.st_dev;
	args->identity[1] = image.st_ino;
	args->identity[2] = image.st_size;
	ipcbus_view lease = ipcbus_view_get(msg->value, "lifetime");
	const char *lease_path =
		ipcbus_view_string(ipcbus_view_get(lease, "path"), NULL);
	const char *member =
		ipcbus_view_string(ipcbus_view_get(lease, "member"), NULL);

	if (!lease_path || strlen(lease_path) >= sizeof(args->path) ||
	    !member || strlen(member) >= sizeof(args->member))
		return -EINVAL;
	strcpy(args->path, lease_path);
	strcpy(args->member, member);
	/* Free expired records and reserve headroom before admitting a Create. */
	vmmgr_operations_prune(server);
	vmmgr_bindings_prune(server);
	error = operation_fd_headroom(server, VMMGR_CREATE_FD_RESERVE);
	if (error)
		return -error;
	error = vmmgr_operation_begin(server, msg, "Create", 0, args,
				      sizeof(*args), &operation);
	args->config.image_fd = image_fd;
	if (error == EALREADY) {
		if (operation->waiting)
			return -EAGAIN;
		if (operation->error != EAGAIN)
			return vmmgr_operation_reply(operation, call, true);
		operation->resumes = 0;
		operation->resume_deadline_ns = 0;
		error = 0;
	}
	if (error)
		return -retryable_fd_error(error);
	if (operation->image < 0)
		operation->image = fcntl(image_fd, F_DUPFD_CLOEXEC, 3);
	if (operation->image < 0) {
		error = retryable_fd_error(errno);
		vmmgr_operation_finish(operation, 0, error);
		return -error;
	}
	if (operation->lease) {
		for (unsigned int i = 0; i < VMMGR_MAX_VMS; i++)
			if (server->workers[i].lease == operation->lease)
				worker = &server->workers[i];
		error = worker ? 0 : ESRCH;
		if (worker)
			(void)ipcbus_death_refresh(worker->link);
	} else {
		error = vmmgr_runtime_lease(server, msg, &caller, &worker);
		if (!error)
			operation->lease = worker->lease;
	}
	if (error) {
		vmmgr_operation_finish(operation, 0, error);
		return -error;
	}
	operation->waiting = ipcbus_defer(call);
	if (operation->waiting)
		operation->resume_deadline_ns = vmmgr_now_ns() +
					      VMMGR_CREATE_RESUME_TIMEOUT_NS;
	if (!operation->waiting) {
		error = retryable_fd_error(errno);
		vmmgr_operation_finish(operation, operation->instance, error);
	}
	return operation->waiting ? 0 : -error;
}

static int on_create(int bus, ipcbus_call *call, const ipcbus_message *msg,
		     void *data)
{
	static const char *const fields[] = {
		"version", "request",  "platform_generation",
		"name",	   "config",   "resources",
		"images",  "lifetime",
	};
	struct vmmgr_server *server = data;

	(void)bus;
	if (!vmmgr_allowed(&server->manager, msg->uid))
		return -EACCES;
	if ((msg->flags & (IPCBUS_MSGF_FDS_TRUNC | IPCBUS_MSGF_NOREPLY)) ||
	    !keys(msg->value, fields, ARRAY_SIZE(fields)))
		return -EINVAL;
	if (!server->runtime)
		return -ENOTSUP;
	if (!request_id(ipcbus_view_get(msg->value, "request")))
		return -EINVAL;
	struct create_arguments *args = calloc(1, sizeof(*args));

	if (!args)
		return -ENOMEM;
	int result = create_vm(server, call, msg, args);

	free(args);
	return result;
}

static int on_list(int bus, ipcbus_call *call, const ipcbus_message *msg,
		   void *data)
{
	static const char *const fields[] = {
		"cursor", "limit", "epoch", "revision",
	};
	struct vmmgr_server *server = data;
	int64_t limit, epoch, revision;
	uint64_t ids[VMMGR_MAX_VMS], collection;
	unsigned int count, start = 0, end;
	size_t cursor_len;
	const char *cursor;
	ipcbus_writer w;

	(void)bus;
	if (!vmmgr_allowed(&server->manager, msg->uid))
		return -EACCES;
	if (!keys(msg->value, fields, 4) ||
	    !ipcbus_view_int(ipcbus_view_get(msg->value, "limit"), &limit) ||
	    limit < 1 || limit > 64)
		return -EINVAL;
	if (!ipcbus_view_is_null(ipcbus_view_get(msg->value, "epoch")) &&
	    (!ipcbus_view_int(ipcbus_view_get(msg->value, "epoch"), &epoch) ||
	     epoch != server->manager.epoch))
		return -ESTALE;
	vmmgr_list(&server->manager, msg->uid, ids, &count, &collection);
	if (!ipcbus_view_is_null(ipcbus_view_get(msg->value, "revision")) &&
	    (!ipcbus_view_int(ipcbus_view_get(msg->value, "revision"), &revision) ||
	     revision != collection))
		return -ESTALE;
	cursor = ipcbus_view_string(ipcbus_view_get(msg->value, "cursor"),
				    &cursor_len);
	if (cursor) {
		char *tail;
		uint64_t last;

		if (!cursor_len || cursor_len > 19 ||
		    ipcbus_view_is_null(ipcbus_view_get(msg->value, "revision")) ||
		    ipcbus_view_is_null(ipcbus_view_get(msg->value, "epoch")))
			return -EINVAL;
		for (size_t i = 0; i < cursor_len; i++)
			if (cursor[i] < '0' || cursor[i] > '9')
				return -EINVAL;
		last = strtoull(cursor, &tail, 10);
		if (*tail || last > INT64_MAX)
			return -EINVAL;
		while (start < count && ids[start] != last)
			start++;
		if (start == count)
			return -ESTALE;
		start++;
	} else if (!ipcbus_view_is_null(ipcbus_view_get(msg->value, "cursor"))) {
		return -EINVAL;
	}
	end = start + limit;
	if (end > count)
		end = count;
	ipcbus_writer_init(&w, NULL, 0);
	ipcbus_write_map_begin(&w);
	put_int(&w, "epoch", server->manager.epoch);
	put_int(&w, "revision", collection);
	ipcbus_write_key(&w, "items");
	ipcbus_write_array_begin(&w);
	for (unsigned int i = start; i < end; i++) {
		char path[192];

		snprintf(path, sizeof(path), "%s/vms/%llu", server->path,
			 (unsigned long long)ids[i]);
		ipcbus_write_map_begin(&w);
		put_string(&w, "path", path);
		put_int(&w, "instance", ids[i]);
		ipcbus_write_map_end(&w);
	}
	ipcbus_write_array_end(&w);
	ipcbus_write_key(&w, "next");
	if (end < count) {
		char next[24];

		snprintf(next, sizeof(next), "%llu", (unsigned long long)ids[end - 1]);
		ipcbus_write_string(&w, next);
	} else {
		ipcbus_write_null(&w);
	}
	ipcbus_write_map_end(&w);
	return reply(call, &w);
}

static int on_limits(int bus, ipcbus_call *call, const ipcbus_message *msg,
		     void *data)
{
	struct vmmgr_server *server = data;
	struct vmmgr_totals totals;
	ipcbus_writer w;

	(void)bus;
	if (!vmmgr_allowed(&server->manager, msg->uid))
		return -EACCES;
	if (!keys(msg->value, NULL, 0))
		return -EINVAL;
	vmmgr_totals(&server->manager, &msg->uid, &totals);
	ipcbus_writer_init(&w, NULL, 0);
	ipcbus_write_map_begin(&w);
	put_int(&w, "epoch", server->manager.epoch);
	put_int(&w, "policy_revision", 1);
	ipcbus_write_key(&w, "limits");
	ipcbus_write_map_begin(&w);
	put_int(&w, "vms", 2);
	put_int(&w, "cpus", 4);
	put_int(&w, "memory_max_bytes", VMMGR_UID_MEMORY);
	put_string(&w, "enforcement", "admission");
	ipcbus_write_map_end(&w);
	ipcbus_write_key(&w, "reserved");
	ipcbus_write_map_begin(&w);
	put_int(&w, "vms", totals.vms);
	put_int(&w, "cpus", totals.cpus);
	put_int(&w, "memory_max_bytes", totals.memory);
	ipcbus_write_map_end(&w);
	ipcbus_write_map_end(&w);
	return reply(call, &w);
}

static int on_find(int bus, ipcbus_call *call, const ipcbus_message *msg,
		   void *data)
{
	static const char *const fields[] = { "request" };
	struct vmmgr_server *server = data;

	(void)bus;
	(void)call;
	if (!vmmgr_allowed(&server->manager, msg->uid))
		return -EACCES;
	if (!keys(msg->value, fields, 1) ||
	    !request_id(ipcbus_view_get(msg->value, "request")))
		return -EINVAL;
	if (server->runtime)
		return vmmgr_operation_find(server, msg, call);
	return -ENOENT;
}

static int on_control(int bus, ipcbus_call *call, const ipcbus_message *msg,
		      void *data)
{
	struct vmmgr_control *control = data;
	struct vmmgr_binding *binding = control->binding;
	struct vmmgr_server *server = binding->server;
	struct vmmgr_caller creator;
	static const char *const fields[] = {
		"epoch",      "instance", "request", "expected_revision",
		"timeout_ms",
	};
	int64_t epoch, instance, revision = 0, timeout = 5000;
	int error;
	bool creating = false;

	(void)bus;
	if (!vmmgr_allowed(&binding->server->manager, msg->uid))
		return -EACCES;
	struct vmmgr_vm *vm = malloc(sizeof(*vm));

	if (!vm)
		return -ENOMEM;
	if (binding->destroyed)
		error = msg->uid == binding->uid ? 0 : EACCES;
	else
		error = vmmgr_get(&server->manager, msg->uid,
				  server->manager.epoch, binding->instance, vm);
	if (!error && !binding->destroyed) {
		creator = vm->creator;
		creating = vm->state == VMMGR_CREATING;
	}
	free(vm);
	if (error)
		return -error;
	if (!server->runtime)
		return -ENOTSUP;
	if (!strcmp(control->method, "Cancel"))
		return -EALREADY;
	if ((msg->flags & (IPCBUS_MSGF_FDS_TRUNC | IPCBUS_MSGF_NOREPLY)) ||
	    !keys(msg->value, fields, ARRAY_SIZE(fields)) ||
	    !request_id(ipcbus_view_get(msg->value, "request")) ||
	    !ipcbus_view_int(ipcbus_view_get(msg->value, "epoch"), &epoch) ||
	    !ipcbus_view_int(ipcbus_view_get(msg->value, "instance"),
			     &instance))
		return -EINVAL;
	if ((uint64_t)epoch != server->manager.epoch ||
	    (uint64_t)instance != binding->instance)
		return -ESTALE;
	if (!strcmp(control->method, "Start") &&
	    !ipcbus_view_int(ipcbus_view_get(msg->value, "expected_revision"),
			     &revision))
		return -EINVAL;
	if (strcmp(control->method, "Start") &&
	    ipcbus_view_get(msg->value, "expected_revision").at)
		return -EINVAL;
	ipcbus_view supplied = ipcbus_view_get(msg->value, "timeout_ms");

	if (supplied.at && (strcmp(control->method, "Stop") ||
			    !ipcbus_view_int(supplied, &timeout) ||
			    timeout < 1 || timeout > 10000))
		return -EINVAL;
	if (binding->destroyed && strcmp(control->method, "Destroy"))
		return -ESHUTDOWN;
	if (!binding->destroyed) {
		error = server->manager.hooks.peer_live(server->manager.hooks.data, &creator);
		if (error)
			return -error;
	}
	if (creating && strcmp(control->method, "Destroy"))
		return -EBUSY;
	if (!strcmp(control->method, "Console")) {
		int stream = -1;

		error = vmmgr_worker_call(server, instance, "Console", 5000,
					  &stream);
		if (error)
			return -error;
		ipcbus_value *value = ipcbus_value_map();

		ipcbus_value_set(value, "stream", ipcbus_value_fd(stream));
		error = ipcbus_reply(call, 0, value) < 0 ? -errno : 0;
		ipcbus_value_free(value);
		close(stream);
		return error;
	}
	error = operation_fd_headroom(server, VMMGR_CONTROL_FD_RESERVE);
	if (error)
		return -error;
	uint64_t signature[] = { epoch, instance, revision, timeout };
	struct vmmgr_operation *operation;

	error = vmmgr_operation_begin(server, msg, control->method, instance,
				      signature, sizeof(signature), &operation);
	if (error == EALREADY) {
		if (operation->error != EAGAIN)
			return vmmgr_operation_reply(operation, call, false);
		error = 0;
	}
	if (error)
		return -retryable_fd_error(error);
	if (binding->destroyed)
		error = 0;
	else if (!strcmp(control->method, "Destroy"))
		error = vmmgr_destroy(&server->manager, msg->uid, epoch,
				      instance);
	else
		error = vmmgr_transition(server, msg->uid, epoch, instance,
					 !strcmp(control->method, "Start"),
					 revision, timeout);
	vmmgr_operation_finish(operation, instance, error);
	return vmmgr_operation_reply(operation, call, false);
}

int vmmgr_private_acl(int handle, uid_t uid, unsigned int access)
{
	struct {
		struct posix_acl_xattr_header header;
		struct posix_acl_xattr_entry entries[5];
	} acl = {
		.header = { POSIX_ACL_XATTR_VERSION },
		.entries = {
			{ ACL_USER_OBJ, 7, ACL_UNDEFINED_ID },
			{ ACL_USER, access, uid },
			{ ACL_GROUP_OBJ, 0, ACL_UNDEFINED_ID },
			{ ACL_MASK, access, ACL_UNDEFINED_ID },
			{ ACL_OTHER, 0, ACL_UNDEFINED_ID },
		},
	};

	if (!uid)
		return ipcbus_chmod(handle, access << 6);
	return ipcbus_set_acl(handle, &acl, sizeof(acl));
}

static struct vmmgr_binding *binding_for(struct vmmgr_server *server,
					uint64_t instance)
{
	for (unsigned int i = 0; i < VMMGR_HISTORY; i++)
		if (server->bindings[i].instance == instance)
			return &server->bindings[i];
	return NULL;
}

static void bus_event(void *data, const struct vmmgr_vm *vm,
		      const char *kind, const char *operation)
{
	struct vmmgr_server *server=data;
	vmmgr_emit_event(server,vm->instance,kind,operation,vm->revision);
}

static void write_status(ipcbus_writer *w, struct vmmgr_server *server,
			 const struct vmmgr_vm *vm)
{
	ipcbus_write_map_begin(w);
	put_int(w, "epoch", server->manager.epoch);
	put_int(w, "instance", vm->instance);
	put_int(w, "revision", vm->revision);
	put_string(w, "state", vmmgr_state_name(vm->state));
	put_string(w, "desired",
		   vm->state == VMMGR_RUNNING ? "running" : "stopped");
	ipcbus_write_key(w, "active_operation");
	ipcbus_write_null(w);
	ipcbus_write_key(w, "last_exit");
	if(vm->last_exit_kind[0]){
		ipcbus_write_map_begin(w);
		put_string(w,"kind",vm->last_exit_kind);
		put_string(w,"reason",vm->last_exit_reason);
		put_int(w,"monotonic_ns",vm->last_event_ns);
		ipcbus_write_map_end(w);
	}else ipcbus_write_null(w);
	ipcbus_write_key(w, "last_error");
	if(vm->last_error){
		ipcbus_write_map_begin(w);
		put_string(w,"stage",vm->last_error_stage[0]?
			vm->last_error_stage:"manager");
		put_int(w,"errno",(uint64_t)vm->last_error);
		put_string(w,"message",strerror(vm->last_error));
		ipcbus_write_map_end(w);
	}else ipcbus_write_null(w);
	ipcbus_write_map_end(w);
}

struct vmmgr_event_snapshot {
	uint64_t instance, revision, last_event_ns;
	int last_error;
	char last_error_stage[16];
	char last_exit_kind[24], last_exit_reason[64];
};

static void write_event(ipcbus_value *event, struct vmmgr_server *server,
		struct vmmgr_binding *binding,
		const struct vmmgr_event_snapshot *vm,
		const char *kind, const char *operation, uint64_t revision)
{
	ipcbus_value_set(event, "kind", ipcbus_value_string(kind));
	ipcbus_value_set(event, "epoch", ipcbus_value_int(server->manager.epoch));
	ipcbus_value_set(event, "instance", ipcbus_value_int(vm->instance));
	ipcbus_value_set(event, "revision", ipcbus_value_int(revision));
	ipcbus_value_set(event, "sequence",
		ipcbus_value_int(++binding->event_sequence));
	ipcbus_value_set(event, "monotonic_ns",
		ipcbus_value_int(vmmgr_now_ns()));
	if(operation)
		ipcbus_value_set(event, "operation", ipcbus_value_string(operation));
	else
		ipcbus_value_set(event, "operation", ipcbus_value_null());
	ipcbus_value *detail=ipcbus_value_map();
	if(detail){
		if(vm->last_exit_kind[0]){
			ipcbus_value_set(detail,"reason",ipcbus_value_string(vm->last_exit_reason));
			ipcbus_value_set(detail,"monotonic_ns",ipcbus_value_int(vm->last_event_ns));
		}
		if(vm->last_error){
			ipcbus_value_set(detail,"errno",ipcbus_value_int(vm->last_error));
			ipcbus_value_set(detail,"stage",ipcbus_value_string(vm->last_error_stage[0]?
				vm->last_error_stage:"manager"));
		}
		if(!strcmp(kind,"oom"))
			ipcbus_value_set(detail,"reason",ipcbus_value_string("oom"));
		if(!strcmp(kind,"removed"))ipcbus_value_set(detail,"reason",ipcbus_value_string("destroyed"));
	}
	ipcbus_value_set(event,"detail",detail);
}

void vmmgr_emit_event(struct vmmgr_server *server, uint64_t instance,
		      const char *kind, const char *operation,
		      uint64_t revision)
{
	struct vmmgr_binding *binding=binding_for(server,instance);
	ipcbus_value *event;
	struct vmmgr_event_snapshot vm={.instance=instance,.revision=revision};
	pthread_mutex_lock(&server->manager.lock);
	for(unsigned i=0;i<VMMGR_MAX_VMS;i++)
		if(server->manager.vms[i].instance==instance){
			const struct vmmgr_vm *source=&server->manager.vms[i];
			vm.instance=source->instance;
			vm.revision=revision?revision:source->revision;
			vm.last_event_ns=source->last_event_ns;
			vm.last_error=source->last_error;
			memcpy(vm.last_error_stage,source->last_error_stage,
			       sizeof(vm.last_error_stage));
			memcpy(vm.last_exit_kind,source->last_exit_kind,
			       sizeof(vm.last_exit_kind));
			memcpy(vm.last_exit_reason,source->last_exit_reason,
			       sizeof(vm.last_exit_reason));
			break;
		}
	pthread_mutex_unlock(&server->manager.lock);
	if(!binding||binding->events<0)return;
	event=ipcbus_value_map();
	if(!event)return;
	write_event(event,server,binding,&vm,kind,operation,vm.revision);
	(void)ipcbus_send_channel(binding->events,event);
	ipcbus_value_free(event);
}

static int update(void *data, const struct vmmgr_vm *vm)
{
	struct vmmgr_server *server = data;
	struct vmmgr_binding *binding = binding_for(server, vm->instance);
	ipcbus_writer w;
	int result;

	if (!binding || binding->status < 0 ||
	    (!server->runtime && binding->operation < 0))
		return ENOENT;
	ipcbus_writer_init(&w, NULL, 0);
	write_status(&w, server, vm);
	result = ipcbus_property_set_writer(binding->status, &w);
	ipcbus_writer_fini(&w);
	if (result < 0)
		return errno;
	if (server->runtime)
		return 0;
	ipcbus_writer_init(&w, NULL, 0);
	ipcbus_write_map_begin(&w);
	put_int(&w, "epoch", server->manager.epoch);
	put_int(&w, "instance", vm->instance);
	put_int(&w, "revision", vm->revision);
	put_string(&w, "state", vm->state == VMMGR_QUARANTINED ?
		   "failed" : "committed");
	ipcbus_write_key(&w, "result");
	ipcbus_write_null(&w);
	ipcbus_write_key(&w, "error");
	ipcbus_write_null(&w);
	ipcbus_write_map_end(&w);
	result = ipcbus_property_set_writer(binding->operation, &w);
	ipcbus_writer_fini(&w);
	return result < 0 ? errno : 0;
}

static void unpublish(void *data, const struct vmmgr_vm *vm)
{
	struct vmmgr_server *server = data;
	struct vmmgr_binding *binding = binding_for(server, vm->instance);

	if (!binding)
		return;
	if (server->runtime && vm->announced) {
		struct timespec now;
		ipcbus_value *status = vmmgr_args();

		vmmgr_int(status, "epoch", server->manager.epoch);
		vmmgr_int(status, "instance", vm->instance);
		vmmgr_int(status, "revision", vm->revision + 1);
		vmmgr_string(status, "state", "destroyed");
		vmmgr_string(status, "desired", "destroyed");
		ipcbus_value_set(status, "active_operation",
				 ipcbus_value_null());
		if(vm->last_exit_kind[0]){
			ipcbus_value *last=ipcbus_value_map();
			ipcbus_value_set(last,"kind",ipcbus_value_string(vm->last_exit_kind));
			ipcbus_value_set(last,"reason",ipcbus_value_string(vm->last_exit_reason));
			ipcbus_value_set(last,"monotonic_ns",ipcbus_value_int(vm->last_event_ns));
			ipcbus_value_set(status,"last_exit",last);
		}else ipcbus_value_set(status,"last_exit",ipcbus_value_null());
		if(vm->last_error){
			ipcbus_value *last=ipcbus_value_map();
			ipcbus_value_set(last,"stage",ipcbus_value_string(vm->last_error_stage[0]?
				vm->last_error_stage:"manager"));
			ipcbus_value_set(last,"errno",ipcbus_value_int(vm->last_error));
			ipcbus_value_set(last,"message",ipcbus_value_string(strerror(vm->last_error)));
			ipcbus_value_set(status,"last_error",last);
		}else ipcbus_value_set(status,"last_error",ipcbus_value_null());
		(void)ipcbus_property_set(binding->status, status);
		ipcbus_value_free(status);
		vmmgr_emit_event(server,vm->instance,"removed",NULL,vm->revision+1);
		clock_gettime(CLOCK_MONOTONIC, &now);
		binding->destroyed = true;
		binding->expires_ns = (uint64_t)now.tv_sec * 1000000000 +
				      now.tv_nsec + UINT64_C(60000000000);
		return;
	}
	while (binding->count)
		ipcbus_close(binding->handles[--binding->count]);
	memset(binding, 0, sizeof(*binding));
}

void vmmgr_bindings_prune(struct vmmgr_server *server)
{
	struct timespec now;

	clock_gettime(CLOCK_MONOTONIC, &now);
	uint64_t time = (uint64_t)now.tv_sec * 1000000000 + now.tv_nsec;

	for (unsigned int i = 0; i < VMMGR_HISTORY; i++) {
		struct vmmgr_binding *binding = &server->bindings[i];

		if (!binding->destroyed)
			continue;
		if (!binding->compacted) {
			unsigned int kept = 0;

			for (unsigned int j = 0; j < binding->count; j++) {
				int handle = binding->handles[j];

				if (handle == binding->status ||
				    handle == binding->destroy) {
					binding->handles[kept++] = handle;
					continue;
				}
				ipcbus_close(handle);
				if(handle==binding->events)binding->events=-1;
			}
			binding->count = kept;
			binding->compacted = true;
		}
		if (time < binding->expires_ns)
			continue;
		while (binding->count)
			ipcbus_close(binding->handles[--binding->count]);
		memset(binding, 0, sizeof(*binding));
	}
}

static int remember(struct vmmgr_binding *binding, int handle,
		    uid_t uid, unsigned int access)
{
	if (handle < 0)
		return errno;
	binding->handles[binding->count++] = handle;
	return vmmgr_private_acl(handle, uid, access) < 0 ? errno : 0;
}

static int publish(void *data, const struct vmmgr_vm *vm)
{
	static const char *const properties[] = {
		"Identity", "Status", "Configuration", "Limits", "Usage",
	};
	static const char *const methods[] = { "Start", "Stop", "Destroy",
					       "Console" };
	struct vmmgr_server *server = data;
	struct vmmgr_binding *binding = NULL;
	unsigned int uid_count = 0;
	char path[192];
	int error;

	if (server->runtime)
		vmmgr_bindings_prune(server);
	for (unsigned int i = 0; i < VMMGR_HISTORY; i++) {
		if (!server->bindings[i].instance) {
			binding = &server->bindings[i];
			continue;
		}
		if (server->bindings[i].uid == vm->creator.uid)
			uid_count++;
	}
	if (!binding || uid_count >= VMMGR_HISTORY_PER_UID)
		return ENOSPC;
	binding->server = server;
	binding->instance = vm->instance;
	binding->uid = vm->creator.uid;
	binding->status = -1;
	binding->operation = -1;
	binding->destroy = -1;
	binding->events = -1;
	snprintf(path, sizeof(path), "%s/vms/%llu", server->path,
		 (unsigned long long)vm->instance);
	for (unsigned int i = 0; i < ARRAY_SIZE(properties); i++) {
		ipcbus_writer w;
		int handle;

		ipcbus_writer_init(&w, NULL, 0);
		if (i == 1) {
			write_status(&w, server, vm);
		} else {
			ipcbus_write_map_begin(&w);
			if (!i) {
				put_int(&w, "epoch", server->manager.epoch);
				put_int(&w, "instance", vm->instance);
				put_int(&w, "owner_uid", vm->creator.uid);
				put_string(&w, "name", vm->config.name);
			} else if (i == 2) {
				put_int(&w, "cpus", vm->config.cpus);
				put_int(&w, "memory_bytes", vm->config.ram);
			} else if (i == 3) {
				put_int(&w, "memory_max_bytes", vm->config.memory);
				put_int(&w, "cpu_quota_us", vm->config.quota_us);
				put_int(&w, "pids_max", vm->config.pids);
				put_string(&w, "enforcement", "admission");
			} else {
				put_string(&w, "accounting", "unavailable");
				put_int(&w, "reserved_memory_bytes",
					vm->config.memory);
			}
			ipcbus_write_map_end(&w);
		}
		handle = ipcbus_create_property_writer(server->bus, path,
				 properties[i], IPCBUS_PROP_READONLY, &w, NULL, NULL);
		ipcbus_writer_fini(&w);
		error = remember(binding, handle, vm->creator.uid, 4);
		if (error)
			return error;
		if (i == 1)
			binding->status = handle;
	}
	for (unsigned int i = 0; i < ARRAY_SIZE(methods); i++) {
		binding->controls[i] =
			(struct vmmgr_control){ binding, methods[i] };
		int handle = ipcbus_create_method(server->bus, path, methods[i],
						  on_control,
						  &binding->controls[i]);

		error = remember(binding, handle, vm->creator.uid, 1);
		if (error)
			return error;
		if (i == 2)
			binding->destroy = handle;
	}
	binding->events = ipcbus_create_channel(server->bus, path, "Events");
	error = remember(binding, binding->events, vm->creator.uid, 4);
	if (error)
		return error;
	if (server->runtime)
		return 0;
	snprintf(path, sizeof(path), "%s/operations/%llu", server->path,
		 (unsigned long long)vm->instance);
	binding->operation = ipcbus_create_property(server->bus, path,
			 "Status", IPCBUS_PROP_READONLY, NULL, NULL, NULL);
	error = remember(binding, binding->operation, vm->creator.uid, 4);
	if (error)
		return error;
	binding->controls[4] = (struct vmmgr_control){ binding, "Cancel" };
	return remember(binding,
			ipcbus_create_method(server->bus, path, "Cancel",
					     on_control, &binding->controls[4]),
			vm->creator.uid, 1);
}

int vmmgr_server_open(struct vmmgr_server *server, const char *path,
		      const struct vmmgr_hooks *hooks)
{
	static const struct {
		const char *name;
		ipcbus_method_cb callback;
	} methods[] = {
		{ "Create", on_create }, { "List", on_list },
		{ "GetLimits", on_limits }, { "FindRequest", on_find },
	};
	ipcbus_writer w;
	int handle, error;

	if (!path || strlen(path) >= sizeof(server->path))
		return EINVAL;
	memset(server, 0, sizeof(*server));
	memcpy(server->path, path, strlen(path) + 1);
	server->bus = ipcbus_create();
	if (server->bus < 0)
		return errno;
	error = vmmgr_init(&server->manager, ipcbus_bus_id(server->bus), hooks);
	if (error)
		goto close_bus;
	server->manager.hooks.publish = publish;
	server->manager.hooks.update = update;
	server->manager.hooks.event = bus_event;
	server->manager.hooks.unpublish = unpublish;
	server->manager.hooks.objects = server;
	if (ipcbus_set_policy(server->bus, path, 0, -1) < 0 ||
	    ipcbus_set_mode(server->bus, 0) < 0) {
		error = errno;
		goto fail;
	}
	for (unsigned int i = 0; i < ARRAY_SIZE(methods); i++) {
		handle = ipcbus_create_method(server->bus, path, methods[i].name,
					      methods[i].callback, server);
		if (handle < 0 || ipcbus_chmod(handle, 0111) < 0) {
			error = errno;
			goto fail;
		}
	}
	ipcbus_writer_init(&w, NULL, 0);
	ipcbus_write_map_begin(&w);
	put_int(&w, "version", 1);
	put_int(&w, "epoch", server->manager.epoch);
	ipcbus_write_key(&w, "ready");
	ipcbus_write_bool(&w, false);
	put_int(&w, "platform_generation", 0);
	ipcbus_write_key(&w, "features");
	ipcbus_write_array_begin(&w);
	ipcbus_write_array_end(&w);
	ipcbus_write_map_end(&w);
	handle = ipcbus_create_property_writer(server->bus, path, "Info",
				IPCBUS_PROP_READONLY, &w, NULL, NULL);
	ipcbus_writer_fini(&w);
	if (handle < 0 || ipcbus_chmod(handle, 0444) < 0) {
		error = errno;
		goto fail;
	}
	server->info = handle;
	return 0;
fail:
	vmmgr_fini(&server->manager);
close_bus:
	ipcbus_destroy(server->bus);
	server->bus = -1;
	return error;
}

int vmmgr_publish_ready(struct vmmgr_server *server)
{
	ipcbus_value *info = vmmgr_args();
	ipcbus_value *features = ipcbus_value_array();

	vmmgr_int(info, "version", 1);
	vmmgr_int(info, "epoch", server->manager.epoch);
	ipcbus_value_set(info, "ready", ipcbus_value_bool(server->runtime));
	vmmgr_int(info, "platform_generation", server->platform.generation);
	if (server->runtime) {
		ipcbus_value_append(features,
				    ipcbus_value_string("native-guest"));
		ipcbus_value_append(
			features,
			ipcbus_value_string("published-member-lease"));
		ipcbus_value_append(features,
				    ipcbus_value_string("admission-limits"));
	}
	ipcbus_value_set(info, "features", features);
	int error = ipcbus_property_set(server->info, info) < 0 ? errno : 0;

	ipcbus_value_free(info);
	if (!error && server->runtime) {
		ipcbus_result result = { 0 };

		if (ipcbus_read_property(server->bus, "/kernel/virt",
					 "Platform", &result) < 0)
			return errno;
		ipcbus_value *platform = ipcbus_value_from_view(result.value);
		ipcbus_value *formats = ipcbus_value_array();

		vmmgr_int(platform, "max-vcpus", 1);
		ipcbus_value_append(formats, ipcbus_value_string("raw"));
		ipcbus_value_set(platform, "boot-formats", formats);
		int handle = ipcbus_create_property(server->bus, server->path,
						    "Platform",
						    IPCBUS_PROP_READONLY,
						    platform, NULL, NULL);

		ipcbus_value_free(platform);
		ipcbus_result_release(server->bus, &result);
		if (handle < 0 || ipcbus_chmod(handle, 0444) < 0)
			error = errno;
	}
	return error;
}

int vmmgr_server_close(struct vmmgr_server *server)
{
	int error = server->runtime ? vmmgr_runtime_close(server) : 0;

	if (!error)
		vmmgr_operations_close(server);
	if (!error)
		error = vmmgr_fini(&server->manager);

	if (error)
		return error;
	if (ipcbus_destroy(server->bus) < 0)
		return errno;
	server->bus = -1;
	return 0;
}
