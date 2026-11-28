// SPDX-License-Identifier: LGPL-3.0-or-later
#include "bus.h"
#include "runtime.h"
#include <aux/ipcbus-virt.h>
#include <errno.h>
#include <fcntl.h>
#include <limits.h>
#include <poll.h>
#include <signal.h>
#include <stdlib.h>
#include <string.h>
#include <sys/eventfd.h>
#include <sys/resource.h>
#include <sys/stat.h>
#include <sys/wait.h>
#include <syscall.h>
#include <unistd.h>

#ifndef SYS_pidfd_open
#define SYS_pidfd_open 434
#endif

struct worker_process {
	struct vmmgr_native native;
	struct vmmgr_request config;
	vm_platform platform;
	uint64_t manager;
	void *image, *dtb;
	size_t image_size, dtb_size;
	bool exiting, running, test_run_oom;
#ifdef CONFIG_SELFTEST
	int test_guest_exit_notify, test_guest_exit_proceed;
#endif
	char console[128];
	uint64_t instance;
	char manager_path[128];
};

struct worker_ready {
	int error;
	uint64_t bus;
};

static struct vmmgr_worker *find_worker(struct vmmgr_server *s, uint64_t id)
{
	for (unsigned int i = 0; i < VMMGR_MAX_VMS; i++)
		if (s->workers[i].instance == id)
			return &s->workers[i];
	return NULL;
}

static int peer_live(void *data, const struct vmmgr_caller *caller)
{
	struct vmmgr_server *server = data;

	for (unsigned int i = 0; i < VMMGR_MAX_VMS; i++) {
		struct vmmgr_worker *worker = &server->workers[i];

		if (worker->lease == caller->process &&
		    worker->connection == caller->connection) {
#ifdef CONFIG_SELFTEST
			if (server->test_force_owner_live)
				return 0;
#endif
			int status = worker->dead ? ESRCH :
				ipcbus_death_status(worker->link);

			if (status == EAGAIN)
				(void)ipcbus_death_refresh(worker->link);
			return status == EINPROGRESS || status == EAGAIN ?
				EAGAIN : status;
		}
	}
	return ESRCH;
}

static void lease_gone(void *data)
{
	struct vmmgr_worker *worker = data;

	worker->dead = true;
	/* Reconcile after dispatch, where closing this subscription is safe. */
}

int vmmgr_runtime_lease(struct vmmgr_server *server, const ipcbus_message *msg,
			struct vmmgr_caller *caller, struct vmmgr_worker **out)
{
	ipcbus_view lifetime = ipcbus_view_get(msg->value, "lifetime");
	size_t path_len, member_len;
	const char *path = ipcbus_view_string(ipcbus_view_get(lifetime, "path"),
					      &path_len);
	const char *member = ipcbus_view_string(
		ipcbus_view_get(lifetime, "member"), &member_len);
	struct vmmgr_worker *worker = NULL;
	unsigned int owned = 0;

	if (ipcbus_view_count(lifetime) != 2 || !path || !path_len ||
	    path_len >= sizeof(server->workers[0].lifetime_path) ||
	    strlen(path) != path_len || !member || !member_len ||
	    member_len >= sizeof(server->workers[0].member) ||
	    strlen(member) != member_len || !msg->bus)
		return EINVAL;
	for (unsigned int i = 0; i < VMMGR_MAX_VMS; i++) {
		struct vmmgr_worker *slot = &server->workers[i];

		if (slot->lease && slot->uid == msg->uid)
			owned++;
		if (!slot->lease && !worker)
			worker = slot;
	}
	if (!worker || owned >= 2 || server->next_lease == INT64_MAX)
		return ENOSPC;
	*worker = (struct vmmgr_worker){
		.server = server,
		.lease = ++server->next_lease,
		.connection = msg->bus,
		.uid = msg->uid,
		.gate = -1,
		.link = -1,
		.pidfd = -1,
	};
	strcpy(worker->lifetime_path, path);
	strcpy(worker->member, member);
	worker->link = ipcbus_link_to_death_async(server->bus, path, member, msg->bus,
					    lease_gone, worker);
	if (worker->link < 0) {
		memset(worker, 0, sizeof(*worker));
		return errno == EACCES ? EACCES : EAGAIN;
	}
	*caller = (struct vmmgr_caller){
		.uid = msg->uid,
		.process = worker->lease,
		.connection = msg->bus,
		.initial_userns = true,
	};
	*out = worker;
	return 0;
}

void vmmgr_lease_release(struct vmmgr_server *server, uint64_t lease)
{
	for (unsigned int i = 0; i < VMMGR_MAX_VMS; i++) {
		struct vmmgr_worker *worker = &server->workers[i];

		if (!lease || worker->lease != lease || worker->instance)
			continue;
		ipcbus_unlink_to_death(worker->link);
		memset(worker, 0, sizeof(*worker));
	}
}

static int console_open(struct worker_process *w)
{
	ipcbus_value *args = vmmgr_args();
	ipcbus_result result = { 0 };

	vmmgr_int(args, "version", 1);
	int error = vmmgr_rpc(w->native.bus, "/kernel/virt", "ConsoleOpen",
			      args, &result);

	if (error)
		return error;
	w->native.stream =
		ipcbus_view_take_fd(ipcbus_view_get(result.value, "stream"));
	const char *path =
		ipcbus_view_string(ipcbus_view_get(result.value, "path"), NULL);

	if (!path || strlen(path) >= sizeof(w->console))
		error = EPROTO;
	else
		strcpy(w->console, path);
	ipcbus_result_release(w->native.bus, &result);
	return w->native.stream < 0 ? EPROTO : error;
}

static void console_close(struct worker_process *w)
{
	if (w->console[0])
		(void)vmmgr_rpc(w->native.bus, w->console, "Stop", vmmgr_args(),
				NULL);
	if (w->native.stream >= 0)
		close(w->native.stream);
	w->native.stream = -1;
	w->console[0] = 0;
}

static int control(int bus, ipcbus_call *call, const ipcbus_message *msg,
		   void *data)
{
	struct worker_process *w = data;
	const char *action =
		ipcbus_view_string(ipcbus_view_get(msg->value, "action"), NULL);
	int error = 0;

	if (msg->uid || msg->bus != w->manager)
		return -EACCES;
	if (!action)
		return -EINVAL;
	if (!strcmp(action, "Start")) {
		if (w->running)
			return -EALREADY;
		if (w->config.console && w->native.stream < 0) {
			error = console_open(w);
			if (error)
				return -error;
		}
		error = vmmgr_native_start(&w->native, &w->config, &w->platform,
					   w->image, w->image_size, w->dtb,
					   w->dtb_size, 0, w->test_run_oom);
		w->test_run_oom = false;
		if (error) {
			int cleanup = vmmgr_native_stop(&w->native, 5000);

			return -(cleanup ? cleanup : error);
		}
		w->running = true;
	} else if (!strcmp(action, "Stop") || !strcmp(action, "Destroy")) {
		int64_t timeout;

		if (!ipcbus_view_int(ipcbus_view_get(msg->value, "timeout"),
				     &timeout) ||
		    timeout < 1 || timeout > 10000)
			return -EINVAL;
		error = vmmgr_native_stop(&w->native, timeout);
		if (!error) {
			w->running = false;
			if (!strcmp(action, "Destroy"))
				w->exiting = true;
			console_close(w);
		}
	} else if (!strcmp(action, "Console")) {
		if (!w->config.console)
			return -ENOTSUP;
		if (w->native.stream < 0) {
			error = console_open(w);
			if (error)
				return -error;
		}
		ipcbus_value *value = vmmgr_args();

		ipcbus_value_set(value, "stream",
				 ipcbus_value_fd(w->native.stream));
		int rc = ipcbus_reply(call, 0, value);

		ipcbus_value_free(value);
		return rc < 0 ? -errno : 0;
	} else if (!strcmp(action, "State")) {
		ipcbus_value *value = vmmgr_args();

		vmmgr_string(value, "state",
			     w->running ? "running" : "stopped");
		int rc = ipcbus_reply(call, 0, value);

		ipcbus_value_free(value);
		return rc < 0 ? -errno : 0;
	} else {
		return -EINVAL;
	}
	(void)bus;
	return -error;
}

static int prepare_image(struct worker_process *w)
{
	struct stat st;
	int fd = w->config.image_fd;

	if (fstat(fd, &st) < 0)
		return errno;
	if (!S_ISREG(st.st_mode) || st.st_size <= 0 || st.st_size % 4 ||
	    (uint64_t)st.st_size > w->config.ram - 65536)
		return EINVAL;
	w->image_size = st.st_size;
	w->image = malloc(w->image_size);
	if (!w->image)
		return ENOMEM;
	size_t offset = 0;

	while (offset < w->image_size) {
		ssize_t n = pread(fd, (char *)w->image + offset,
				  w->image_size - offset, offset);

		if (n <= 0)
			return n < 0 ? errno : EIO;
		offset += n;
	}
	close(fd);
	w->config.image_fd = -1;
	vm_config *cfg = calloc(1, sizeof(*cfg));
	vm_layout layout = {
		.ram_base = w->platform.ram_base_default,
		.ram_size = w->config.ram,
		.dtb_address =
			w->platform.ram_base_default + w->config.ram - 65536,
		.dtb_size = 65536,
		.device_mmio = { w->platform.mmio_base },
		.device_irq = { w->platform.spi_first - 32 },
	};
	char error[256];

	w->dtb = malloc(65536);
	if (!cfg || !w->dtb) {
		free(cfg);
		return ENOMEM;
	}
	cfg->cpus = w->config.cpus;
	strcpy(cfg->cmdline, w->config.cmdline);
	if (w->config.serial) {
		cfg->n_devices = 1;
		cfg->devices[0] = (vm_device) {
			.type = w->config.serial == 1 ? VM_DEVICE_PL011 :
							VM_DEVICE_NS16550,
			.clock_hz = w->config.serial == 1 ? 24000000 : 1843200,
			.baud = 115200,
			.io_width = w->config.serial == 1 ? 4 : 1,
		};
	}
	int rc = vm_dtb_generate(cfg, &w->platform, &layout, w->dtb, 65536,
				 &w->dtb_size, error, sizeof(error));

	free(cfg);
	return rc ? EINVAL : 0;
}

static void worker_process(struct vmmgr_server *server,
			   struct vmmgr_worker *slot, const struct vmmgr_vm *vm,
			   int gate, int ready)
{
	struct worker_process *w = calloc(1, sizeof(*w));

	if (!w)
		_exit(1);
	w->config = vm->config;
	w->platform = server->platform;
#ifdef CONFIG_SELFTEST
	w->test_run_oom = server->test_run_oom_once;
#endif
	w->manager = server->manager.epoch;
	w->instance = vm->instance;
	strcpy(w->manager_path, server->path);
	w->native = (struct vmmgr_native){
		.bus = -1,
		.owner = -1,
		.stream = -1,
		.stage = -1,
	};
	int keep[5] = { gate, ready, vm->config.image_fd };
	unsigned int keep_count = 3;

#ifdef CONFIG_SELFTEST
	w->test_guest_exit_notify = -1;
	w->test_guest_exit_proceed = -1;
	if (server->test_guest_exit_once) {
		w->test_guest_exit_notify = server->test_guest_exit_notify;
		w->test_guest_exit_proceed = server->test_guest_exit_proceed;
		keep[keep_count++] = w->test_guest_exit_notify;
		keep[keep_count++] = w->test_guest_exit_proceed;
	}
#endif

	/* Drop every inherited capability, including the manager's bus. */
	for (unsigned int fd = 3, next; fd < UINT_MAX; fd = next + 1) {
		next = UINT_MAX;
		for (unsigned int i = 0; i < keep_count; i++)
			if (keep[i] >= (int)fd && (unsigned int)keep[i] < next)
				next = keep[i];
		if (next > fd)
			close_range(fd, next - 1, 0);
		if (next == UINT_MAX)
			break;
	}
	struct rlimit files = { 64, 64 };
	int error = setrlimit(RLIMIT_NOFILE, &files) < 0 ? errno : 0;

	w->native.bus = ipcbus_create();
	if (!error && w->native.bus < 0)
		error = errno;
	if (!error) {
		ipcbus_value *args = vmmgr_args();

		vmmgr_string(args, "group", slot->group);
		error = vmmgr_rpc(w->native.bus, "/kernel/cgroup", "Join", args,
				  NULL);
	}
	if (!error)
		error = prepare_image(w);
	if (!error && w->config.console)
		error = console_open(w);
	if (!error && (ipcbus_set_mode(w->native.bus, 0) < 0 ||
		       ipcbus_create_method(w->native.bus, slot->path,
					    "Control", control, w) < 0))
		error = errno;
	struct worker_ready prepared = { error, ipcbus_bus_id(w->native.bus) };

	if (write(ready, &prepared, sizeof(prepared)) != sizeof(prepared))
		error = EPIPE;
	close(ready);
	while (!error && !w->exiting) {
		struct pollfd fds[4] = {
			{ w->native.bus, POLLIN, 0 },
			{ gate, POLLIN | POLLHUP, 0 },
		};
		unsigned int count = 2;

		for (unsigned int i = 0; i < w->native.count; i++)
			fds[count++] =
				(struct pollfd){ w->native.cpus[i].complete,
						 POLLIN, 0 };
		int rc = poll(fds, count, -1);

		if (rc < 0) {
			if (errno == EINTR)
				continue;
			error = errno;
			break;
		}
		if (fds[1].revents)
			break;
		if (fds[0].revents && ipcbus_poll(w->native.bus, 0) < 0)
			error = errno;
		/* A run completion is authoritative; guest shutdown releases the VM. */
		for (unsigned int i = 0; !error && i < w->native.count; i++) {
			aux_virt_run_page *page = w->native.cpus[i].page;
			uint64_t done = __atomic_load_n(&page->complete_seq,
							__ATOMIC_ACQUIRE);

			if (!done || done != page->request_seq)
				continue;
			eventfd_t value;

			(void)eventfd_read(w->native.cpus[i].complete, &value);
			if (page->reason == AUX_VIRT_RUN_REASON_SHUTDOWN ||
			    page->reason == AUX_VIRT_RUN_REASON_CANCELLED) {
				error = vmmgr_native_stop(&w->native, 5000);
				w->running = false;
				console_close(w);
				if (!error) {
					ipcbus_value *args = vmmgr_args();

					vmmgr_int(args, "instance",
						  w->instance);
					vmmgr_string(args, "reason", "guest-exit");
					if (ipcbus_call_method_oneway(
						    w->native.bus,
						    w->manager_path,
						    "WorkerStopped", args) < 0)
						error = errno;
					ipcbus_value_free(args);
				}
	#ifdef CONFIG_SELFTEST
					if (!error && w->test_guest_exit_notify >= 0) {
						char marker = 'F', proceed;
						struct pollfd exit_gate = {
							.fd = w->test_guest_exit_proceed,
							.events = POLLIN,
						};

						if (write(w->test_guest_exit_notify, &marker, 1) != 1 ||
						    poll(&exit_gate, 1, 10000) <= 0 ||
						    read(w->test_guest_exit_proceed, &proceed, 1) != 1)
							error = EIO;
						else {
							marker = 'P';
							(void)write(w->test_guest_exit_notify, &marker, 1);
							_exit(0);
						}
					}
#endif
				break;
			}
			if (page->error == ENOMEM) {
				ipcbus_value *args = vmmgr_args();

				vmmgr_int(args, "instance", w->instance);
				vmmgr_string(args, "reason", "oom");
				if (ipcbus_call_method_oneway(w->native.bus,
						w->manager_path, "WorkerStopped", args) < 0)
					error = errno;
				ipcbus_value_free(args);
				w->running = false;
				w->exiting = true;
				break;
			}
			if (page->error ||
			    page->reason == AUX_VIRT_RUN_REASON_FAULT ||
			    page->reason == AUX_VIRT_RUN_REASON_MMIO) {
				error = page->error ? page->error : EIO;
				break;
			}
			__atomic_store_n(&page->request_seq, done + 1,
					 __ATOMIC_RELEASE);
			if (eventfd_write(w->native.cpus[i].submit, 1))
				error = errno;
		}
	}
	int cleanup = vmmgr_native_stop(&w->native, 5000);

	console_close(w);
	if (w->native.bus >= 0)
		ipcbus_destroy(w->native.bus);
	free(w->image);
	free(w->dtb);
	close(gate);
	_exit(error || cleanup ? 1 : 0);
}

static int prepare(void *data, const struct vmmgr_vm *vm)
{
	struct vmmgr_server *server = data;
	struct vmmgr_worker *slot = NULL;
	int ready[2], gate[2], error;
	struct worker_ready status;
	char name[32];

	for (unsigned int i = 0; i < VMMGR_MAX_VMS; i++)
		if (server->workers[i].lease == vm->creator.process)
			slot = &server->workers[i];
	if (!slot)
		return ESRCH;
	slot->instance = vm->instance;
	snprintf(slot->path, sizeof(slot->path), "%s/internal/%llu/%llu",
		 server->path, (unsigned long long)server->manager.epoch,
		 (unsigned long long)vm->instance);
	snprintf(name, sizeof(name), "v%llu", (unsigned long long)vm->instance);
	error = vmmgr_group_create(server->bus, server->group, name,
				   slot->group, sizeof(slot->group));
	if (error)
		return error;
	if (pipe(ready))
		return errno;
	if (pipe(gate)) {
		error = errno;
		close(ready[0]);
		close(ready[1]);
		return error;
	}
	slot->pid = fork();
	if (!slot->pid) {
		close(ready[0]);
		close(gate[1]);
		worker_process(server, slot, vm, gate[0], ready[1]);
	}
#ifdef CONFIG_SELFTEST
	server->test_run_oom_once = false;
	if (server->test_guest_exit_once) {
		close(server->test_guest_exit_notify);
		close(server->test_guest_exit_proceed);
		server->test_guest_exit_notify = -1;
		server->test_guest_exit_proceed = -1;
		server->test_guest_exit_once = false;
	}
#endif
	close(ready[1]);
	close(gate[0]);
	slot->gate = gate[1];
	if (slot->pid < 0)
		error = errno;
	else {
		error = 0;
		struct pollfd fd = { ready[0], POLLIN | POLLHUP, 0 };

#ifdef CONFIG_SELFTEST
		if (server->test_pidfd_fail_once) {
			char proceed;
			struct pollfd gate = {
				.fd = server->test_pidfd_proceed,
				.events = POLLIN,
			};

			server->test_pidfd_fail_once = false;
			error = EMFILE;
			if (write(server->test_pidfd_notify, "x", 1) != 1 ||
			    poll(&gate, 1, 10000) <= 0 ||
			    read(server->test_pidfd_proceed, &proceed, 1) != 1)
				error = EIO;
			close(server->test_pidfd_notify);
			close(server->test_pidfd_proceed);
			server->test_pidfd_notify = -1;
			server->test_pidfd_proceed = -1;
		} else
#endif
		{
			slot->pidfd = syscall(SYS_pidfd_open, (long)slot->pid, 0);
			if (slot->pidfd < 0)
				error = errno;
		}
		if (!error && poll(&fd, 1, 10000) <= 0)
			error = ETIMEDOUT;
		else if (!error && read(ready[0], &status, sizeof(status)) !=
			 sizeof(status))
			error = EIO;
		else if (!error) {
			error = status.error;
			slot->worker_bus = status.bus;
		}
	}
	close(ready[0]);
	return error;
}

int vmmgr_worker_call(struct vmmgr_server *server, uint64_t instance,
		      const char *method, unsigned int timeout, int *stream)
{
	struct vmmgr_worker *slot = find_worker(server, instance);
	ipcbus_result reply = { 0 };
	ipcbus_value *args = vmmgr_args();

	if (!slot || slot->pid <= 0) {
		ipcbus_value_free(args);
		return ESRCH;
	}
	vmmgr_string(args, "action", method);
	vmmgr_int(args, "timeout", timeout);
	int error = vmmgr_rpc(server->bus, slot->path, "Control", args, &reply);
	if (!strcmp(method, "Start") && error == ENOMEM) {
		slot->guest_oom = true;
		slot->stopped = true;
	}

	if (!error && stream) {
		*stream = ipcbus_view_take_fd(
			ipcbus_view_get(reply.value, "stream"));
		if (*stream < 0)
			error = EPROTO;
	}
	ipcbus_result_release(server->bus, &reply);
	return error;
}

static int release(void *data, const struct vmmgr_vm *vm)
{
	struct vmmgr_server *server = data;
	struct vmmgr_worker *slot = find_worker(server, vm->instance);
	int status, error = 0;

	if (!slot)
		return 0;
	if (slot->pid > 0) {
		int result = vmmgr_worker_call(server, vm->instance, "Destroy",
					       5000, NULL);

		if (slot->gate >= 0) {
			close(slot->gate);
			slot->gate = -1;
		}
		/* This own child is never reaped before its retained PID is cleared. */
		if (result)
			(void)kill(slot->pid, SIGKILL);
		if (slot->pidfd < 0) {
			(void)kill(slot->pid, SIGKILL);
			for (;;) {
				pid_t waited = waitpid(slot->pid, &status, 0);

				if (waited == slot->pid ||
				    (waited < 0 && errno == ECHILD))
					break;
				if (waited < 0 && errno == EINTR)
					continue;
				return waited < 0 ? errno : EIO;
			}
		} else {
			uint64_t deadline = vmmgr_now_ns() + UINT64_C(5000000000);
			struct pollfd fd = { slot->pidfd, POLLIN, 0 };

			for (;;) {
				uint64_t now = vmmgr_now_ns();

				if (now >= deadline)
					return ETIMEDOUT;
				int rc = poll(&fd, 1,
					      (deadline - now + 999999) / 1000000);

				if (rc > 0)
					break;
				if (rc < 0 && errno != EINTR)
					return errno;
			}
			pid_t waited;

			do {
				waited = waitpid(slot->pid, &status, WNOHANG);
			} while (waited < 0 && errno == EINTR);
			if (waited != slot->pid &&
			    !(waited < 0 && errno == ECHILD))
				return waited < 0 ? errno : EIO;
		}
		slot->pid = 0;
	}
	/* Owner-FD close must drain the kernel workers before admission returns. */
	if (slot->group[0])
		error = vmmgr_group_drain(slot->group, 5000);
	if (!error && slot->group[0])
		error = vmmgr_group_action(server->bus, slot->group, "Remove");
	if (error)
		return error;
	if (slot->gate >= 0)
		close(slot->gate);
	if (slot->link >= 0)
		ipcbus_unlink_to_death(slot->link);
	if (slot->pidfd >= 0)
		close(slot->pidfd);
	memset(slot, 0, sizeof(*slot));
	return 0;
}

static int worker_stopped(int bus, ipcbus_call *call, const ipcbus_message *msg,
			  void *data)
{
	struct vmmgr_server *server = data;
	int64_t instance;
	const char *reason;

	(void)bus;
	(void)call;
	if (msg->uid)
		return -EACCES;
	if (ipcbus_view_count(msg->value) < 1 ||
	    ipcbus_view_count(msg->value) > 2 ||
	    !ipcbus_view_int(ipcbus_view_get(msg->value, "instance"),
			     &instance))
		return -EINVAL;
	struct vmmgr_worker *slot = find_worker(server, instance);

	if (!slot || slot->worker_bus != msg->bus)
		return -EACCES;
#ifdef CONFIG_SELFTEST
	if (server->test_guest_exit_gate) {
		char marker = 'C', proceed;
		struct pollfd gate = {
			.fd = server->test_guest_exit_callback_proceed,
			.events = POLLIN,
		};

		if (write(server->test_guest_exit_callback_notify, &marker, 1) != 1 ||
		    poll(&gate, 1, 10000) <= 0 ||
		    read(server->test_guest_exit_callback_proceed, &proceed, 1) != 1) {
			marker = 'X';
			(void)write(server->test_guest_exit_callback_notify, &marker, 1);
			return -EIO;
		}
		server->test_guest_exit_callback_notify = -1;
		server->test_guest_exit_callback_proceed = -1;
		server->test_guest_exit_gate = false;
	}
#endif
	reason=ipcbus_view_string(ipcbus_view_get(msg->value,"reason"),NULL);
	if(reason&&!strcmp(reason,"guest-exit"))slot->guest_exit=true;
	if(reason&&!strcmp(reason,"oom"))slot->guest_oom=true;
	slot->stopped = true;
	return 0;
}

int vmmgr_runtime_open(struct vmmgr_server *server)
{
	char name[48];
	int error = vmmgr_platform_read(server->bus, &server->platform);

	if (error)
		return error;
	if (ipcbus_create_method(server->bus, server->path, "WorkerStopped",
				 worker_stopped, server) < 0)
		return errno;
	snprintf(name, sizeof(name), "vmmgrd-%llu",
		 (unsigned long long)server->manager.epoch);
	error = vmmgr_group_create(server->bus, "/", name, server->group,
				   sizeof(server->group));
	if (error)
		return error;
	server->manager.hooks.data = server;
	server->manager.hooks.contained = true;
	server->manager.hooks.peer_live = peer_live;
	server->manager.hooks.prepare = prepare;
	server->manager.hooks.release = release;
	server->runtime = true;
	return 0;
}

void vmmgr_runtime_sweep(struct vmmgr_server *server)
{
	for (unsigned int i = 0; i < VMMGR_MAX_VMS; i++) {
		struct vmmgr_worker *slot = &server->workers[i];
		int status;
		bool exited = false;
		bool defer_revoke = false;

		if (slot->lease && slot->pid > 0) {
			pid_t waited;

			do {
				waited = waitpid(slot->pid, &status, WNOHANG);
			} while (waited < 0 && errno == EINTR);
			if (waited == slot->pid ||
			    (waited < 0 && errno == ECHILD)) {
				slot->pid = 0;
				exited = true;
				slot->dead = true;
#ifdef CONFIG_SELFTEST
				if (server->test_guest_exit_reaped_notify >= 0) {
					char marker = 'W';

					(void)write(server->test_guest_exit_reaped_notify,
						    &marker, 1);
					close(server->test_guest_exit_reaped_notify);
					server->test_guest_exit_reaped_notify = -1;
				}
#endif
			}
		}
		if (slot->stopped) {
			struct vmmgr *mgr = &server->manager;
			bool had_guest_fact = slot->guest_exit || slot->guest_oom;

			for (unsigned int j = 0; j < VMMGR_MAX_VMS; j++) {
				struct vmmgr_vm *vm = &mgr->vms[j];

				if (vm->instance != slot->instance || vm->busy)
					continue;
				if (slot->guest_oom) {
					vm->state = VMMGR_FAILED;
					vm->revision++;
					vm->last_event_ns = vmmgr_now_ns();
					vm->last_error = ENOMEM;
					strlcpy(vm->last_error_stage, "worker",
						sizeof(vm->last_error_stage));
					mgr->hooks.update(mgr->hooks.objects, vm);
					if (mgr->hooks.event)
						mgr->hooks.event(mgr->hooks.data, vm, "oom", NULL);
					defer_revoke = true;
				} else if (slot->guest_exit &&
					   (vm->state == VMMGR_RUNNING ||
					    vm->state == VMMGR_STOPPED ||
					    vm->state == VMMGR_FAILED)) {
					/* Stop may have committed before the worker fact arrived.
					 * Preserve the terminal fact and let the next sweep
					 * finish lease/group teardown. */
					vm->state = VMMGR_STOPPED;
					vm->revision++;
					strcpy(vm->last_exit_kind, "guest-exit");
					strcpy(vm->last_exit_reason, "guest-shutdown");
					vm->last_event_ns = vmmgr_now_ns();
					vm->last_error = 0;
					mgr->hooks.update(mgr->hooks.objects, vm);
					if (mgr->hooks.event)
						mgr->hooks.event(mgr->hooks.data, vm, "guest-exit", NULL);
					defer_revoke = true;
				}
			}
			/* Preserve a committed terminal event for the next sweep to tear
			 * down its lease and group. Unknown or in-progress states revoke now.
			 */
			if (!had_guest_fact)
				defer_revoke = false;
		}
		slot->guest_exit = false;
		slot->guest_oom = false;
		slot->stopped = false;
		if (slot->lease && (slot->dead || exited) && !defer_revoke) {
			uint64_t lease = slot->lease;
			bool unprepared = !slot->instance;

			slot->dead = true;
			(void)vmmgr_revoke(&server->manager, lease, 0);
			if (slot->lease == lease && unprepared)
				vmmgr_lease_release(server, lease);
			else if (slot->lease == lease) {
				ipcbus_unlink_to_death(slot->link);
				memset(slot, 0, sizeof(*slot));
			}
			}
	}
	vmmgr_creates_resume(server);
}

int vmmgr_runtime_close(struct vmmgr_server *server)
{
	for (unsigned int i = 0; i < VMMGR_MAX_VMS; i++)
		if (server->workers[i].lease) {
			vmmgr_revoke(&server->manager, server->workers[i].lease,
				     0);
			vmmgr_lease_release(server, server->workers[i].lease);
		}
	if (server->group[0])
		return vmmgr_group_action(server->bus, server->group, "Remove");
	return 0;
}
