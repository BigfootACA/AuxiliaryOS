// SPDX-License-Identifier: LGPL-3.0-or-later
#include <errno.h>
#include <fcntl.h>
#include "../bus.h"
#include <ipcbus.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include <sys/mman.h>
#include <sys/resource.h>
#include <sys/wait.h>
#include <unistd.h>

enum fault { NONE, NEGATIVE, HELD };
static enum fault injected;
static char path[128];
static unsigned int passed, failed;
static struct vmmgr_server manager;
static unsigned int prepared, released;
static bool release_saw_guest_exit;
static bool after_prepare, replied;
static int response;
static uint64_t created;
static bool pause_initial, pending_observed;
static unsigned int lookup_outcome;
#define MAX_DELAYED_LOOKUPS 8
static ipcbus_call *delayed[MAX_DELAYED_LOOKUPS];
static unsigned int delayed_count;
static bool fd_release_fault;
static unsigned int release_failures;

static void check(bool ok, const char *name)
{
	printf("vmmgrd owner: %s: %s\n", ok ? "PASS" : "FAIL", name);
	if (ok)
		passed++;
	else
		failed++;
}

extern int __real_ipcbus_sys_call_async(int bus,
				       const struct ipcbus_call_args *args);

static bool owner_list(const struct ipcbus_call_args *args)
{
	return !strcmp((const char *)(uintptr_t)args->path, "/bus") &&
		!strcmp((const char *)(uintptr_t)args->name, "List");
}

int __wrap_ipcbus_sys_call_async(int bus,
				const struct ipcbus_call_args *args)
{
	if (!owner_list(args) || injected == NONE)
		return __real_ipcbus_sys_call_async(bus, args);
	struct ipcbus_call_args redirected = *args;

	redirected.path = (uintptr_t)path;
	redirected.name = (uintptr_t)"Fault";
	return __real_ipcbus_sys_call_async(bus, &redirected);
}

static int method(int bus, ipcbus_call *call, const ipcbus_message *msg,
		   void *data)
{
	(void)bus;
	(void)call;
	(void)msg;
	if (data && injected == HELD) {
		if (delayed_count >= ARRAY_SIZE(delayed))
			return -ENOMEM;
		delayed[delayed_count] = ipcbus_defer(call);
		if (!delayed[delayed_count])
			return -errno;
		delayed_count++;
		return 0;
	}
	return data && injected == NEGATIVE ? -EIO : 0;
}

static uint64_t millis(void)
{
	struct timespec now;

	clock_gettime(CLOCK_MONOTONIC, &now);
	return (uint64_t)now.tv_sec * 1000 + now.tv_nsec / 1000000;
}

static int peer(void *data, const struct vmmgr_caller *caller)
{
	struct vmmgr_server *server = data;

	for (unsigned int i = 0; i < VMMGR_MAX_VMS; i++) {
		struct vmmgr_worker *worker = &server->workers[i];

		if (worker->lease != caller->process)
			continue;
		if (server->test_force_owner_live)
			return 0;
		int status = ipcbus_death_status(worker->link);

		if (!status && pause_initial) {
			pause_initial = false;
			injected = HELD;
			status = ipcbus_death_refresh(worker->link);
		}
		return status == EINPROGRESS ? EAGAIN : status;
	}
	return ESRCH;
}

static int prepare(void *data, const struct vmmgr_vm *vm)
{
	struct vmmgr_server *server = data;

	prepared++;
	for (unsigned int i = 0; i < VMMGR_MAX_VMS; i++) {
		struct vmmgr_worker *worker = &server->workers[i];

		if (worker->lease != vm->creator.process)
			continue;
		worker->instance = vm->instance;
		if (after_prepare) {
			injected = NEGATIVE;
			ipcbus_death_refresh(worker->link);
		}
	}
	return 0;
}

static int release(void *data, const struct vmmgr_vm *vm)
{
	struct vmmgr_server *server = data;

	released++;
	release_saw_guest_exit = !strcmp(vm->last_exit_kind, "guest-exit");
	if (fd_release_fault) {
		release_failures++;
		return EIO;
	}
	for (unsigned int i = 0; i < VMMGR_MAX_VMS; i++) {
		struct vmmgr_worker *worker = &server->workers[i];

		if (worker->instance != vm->instance)
			continue;
		worker->instance = 0;
		vmmgr_lease_release(server, worker->lease);
	}
	return 0;
}

static void answered(int bus, int handle, const ipcbus_message *msg, void *data)
{
	int64_t instance = 0;

	(void)bus;
	(void)handle;
	(void)data;
	response = msg->error ? -msg->error : msg->status;
	ipcbus_view_int(ipcbus_view_get(msg->value, "instance"), &instance);
	created = instance;
	replied = true;
}

static void answer_lookup(int bus)
{
	if (!delayed_count)
		return;
	for (unsigned int i = 0; i < VMMGR_MAX_VMS; i++) {
		struct vmmgr_vm *vm = &manager.manager.vms[i];

		if (vm->state != VMMGR_CREATING || vm->prepared || vm->busy)
			continue;
		for (unsigned int j = 0; j < VMMGR_HISTORY; j++) {
			struct vmmgr_operation *op = &manager.operations[j];

			if (op->instance == vm->instance && op->waiting && op->lease &&
			    op->image >= 0 && !replied)
				pending_observed = true;
		}
	}
	ipcbus_value *value = ipcbus_value_array();

	if (!lookup_outcome) {
		ipcbus_value *entry = vmmgr_args();

		vmmgr_string(entry, "path", path);
		vmmgr_string(entry, "name", "Alive");
		vmmgr_int(entry, "kind", IPCBUS_OBJ_METHOD);
		vmmgr_int(entry, "bus", ipcbus_bus_id(bus));
		ipcbus_value_append(value, entry);
	}
	for (unsigned int i = 0; i < delayed_count; i++) {
		ipcbus_reply(delayed[i],
			     lookup_outcome == 1 || lookup_outcome == 3 ? -EIO : 0,
			     value);
		delayed[i] = NULL;
	}
	ipcbus_value_free(value);
	delayed_count = 0;
	injected = NONE;
}

static int invoke(int bus, const char *target, const char *name,
		   const ipcbus_value *args)
{
	replied = false;
	int call = ipcbus_call_method_async(bus, target, name, args, 2000,
					  answered, NULL);
	uint64_t end = millis() + 2500;

	while (call >= 0 && !replied && millis() < end) {
		ipcbus_poll(bus, 0);
		ipcbus_poll(manager.bus, 0);
		vmmgr_runtime_sweep(&manager);
		answer_lookup(bus);
	}
	return replied ? response : -ETIMEDOUT;
}

struct deferred_answer {
	bool done;
	int status;
	uint64_t instance;
};

static void deferred_answered(int bus, int handle, const ipcbus_message *msg,
			      void *data)
{
	struct deferred_answer *answer = data;
	int64_t instance = 0;

	(void)bus;
	(void)handle;
	answer->status = msg->error ? -msg->error : msg->status;
	ipcbus_view_int(ipcbus_view_get(msg->value, "instance"), &instance);
	answer->instance = instance;
	answer->done = true;
}

/* Leave exactly one descriptor below the current soft limit. */
static int constrain_fd_table(struct rlimit *saved)
{
	struct rlimit tight;
	int first;

	if (getrlimit(RLIMIT_NOFILE, saved) < 0)
		return -1;
	first = fcntl(manager.bus, F_DUPFD_CLOEXEC, 3);
	if (first < 0 || (rlim_t)first >= saved->rlim_max) {
		if (first >= 0)
			close(first);
		errno = EMFILE;
		return -1;
	}
	close(first);
	tight = *saved;
	tight.rlim_cur = (rlim_t)first + 1;
	if (setrlimit(RLIMIT_NOFILE, &tight) < 0)
		return -1;
	int held = fcntl(manager.bus, F_DUPFD_CLOEXEC, 3);

	if (held < 0) {
		int error = errno;

		(void)setrlimit(RLIMIT_NOFILE, saved);
		errno = error;
		return -1;
	}
	return held;
}

static ipcbus_value *create_args(int image)
{
	ipcbus_value *args = vmmgr_args(), *config = vmmgr_args();
	ipcbus_value *images = vmmgr_args(), *lifetime = vmmgr_args();

	vmmgr_int(args, "version", 1);
	vmmgr_int(args, "platform_generation", 1);
	vmmgr_string(args, "request", after_prepare ? "prepared" : "initial");
	vmmgr_string(args, "name", "owner-lookup");
	vmmgr_string(config, "architecture", "arm64");
	vmmgr_string(config, "memory_model", "host");
	vmmgr_string(config, "format", "raw");
	vmmgr_string(config, "cmdline", "");
	vmmgr_int(config, "memory_bytes", 2 * VMMGR_MIB);
	ipcbus_value_set(config, "devices", ipcbus_value_array());
	ipcbus_value_set(args, "config", config);
	ipcbus_value_set(args, "resources", vmmgr_args());
	ipcbus_value_set(images, "kernel", ipcbus_value_fd(image));
	ipcbus_value_set(args, "images", images);
	vmmgr_string(lifetime, "path", path);
	vmmgr_string(lifetime, "member", "Alive");
	ipcbus_value_set(args, "lifetime", lifetime);
	return args;
}

static void pending_exit_after_stop_test(void)
{
	struct vmmgr_hooks hooks = {
		.contained = true, .peer_live = peer,
		.prepare = prepare, .release = release,
		.data = &manager,
	};
	struct vmmgr_worker *slot;
	struct vmmgr_vm *vm;
	unsigned int released_before;
	char service[128];

	snprintf(service, sizeof(service), "/test/vmmgrd-overlap/%d", getpid());
	check(!vmmgr_server_open(&manager, service, &hooks),
	      "publish isolated Stop and guest-exit race fixture");
	if (manager.bus < 0)
		return;
	manager.runtime = true;
	slot = &manager.workers[0];
	vm = &manager.manager.vms[0];
	released_before = released;
	release_saw_guest_exit = false;
	*slot = (struct vmmgr_worker){
		.lease = 91, .instance = 9001, .link = -1,
		.dead = true, .stopped = true, .guest_exit = true,
	};
	*vm = (struct vmmgr_vm){
		.instance = slot->instance, .revision = 1,
		.creator = { .process = slot->lease },
		.state = VMMGR_STOPPED, .prepared = true,
	};
	/* Stop committed first; the worker's terminal fact is still pending. */
	check(vmmgr_poll_timeout(&manager) == 0,
	      "dead owner keeps the manager pollable before terminal cleanup");
	vmmgr_runtime_sweep(&manager);
	check(!slot->lease && vm->state == VMMGR_EMPTY &&
		      released == released_before + 1 && release_saw_guest_exit &&
		      !slot->stopped && !slot->guest_exit,
	      "Stop state consumes guest-exit and releases its dead owner lease");
	check(!vmmgr_server_close(&manager),
	      "close isolated Stop and guest-exit race fixture");
}

static void pending_exit_after_waitpid_test(void)
{
	struct vmmgr_hooks hooks = {
		.contained = true, .peer_live = peer,
		.prepare = prepare, .release = release,
		.data = &manager,
	};
	struct vmmgr_worker *slot;
	struct vmmgr_vm *vm;
	unsigned int released_before;
	char service[128];
	pid_t child;
	siginfo_t info = { 0 };

	snprintf(service, sizeof(service), "/test/vmmgrd-waitpid/%d", getpid());
	check(!vmmgr_server_open(&manager, service, &hooks),
	      "publish real waitpid guest-exit regression fixture");
	if (manager.bus < 0)
		return;
	manager.runtime = true;
	slot = &manager.workers[0];
	vm = &manager.manager.vms[0];
	child = fork();
	if (child == 0)
		_exit(0);
	check(child > 0, "spawn exited worker for waitpid regression");
	if (child <= 0) {
		(void)vmmgr_server_close(&manager);
		return;
	}
	for (unsigned int attempt = 0; attempt < 200; attempt++) {
		memset(&info, 0, sizeof(info));
		if (!waitid(P_PID, child, &info, WEXITED | WNOHANG | WNOWAIT) &&
		    info.si_pid == child)
			break;
		usleep(1000);
	}
	check(info.si_pid == child,
	      "observe worker exit without consuming the production waitpid");
	released_before = released;
	release_saw_guest_exit = false;
	*slot = (struct vmmgr_worker){
		.lease = 92, .instance = 9002, .pid = child,
		.gate = -1, .link = -1, .pidfd = -1,
		.stopped = true, .guest_exit = true,
	};
	*vm = (struct vmmgr_vm){
		.instance = slot->instance, .revision = 1,
		.creator = { .process = slot->lease },
		.state = VMMGR_STOPPED, .prepared = true,
	};
	vmmgr_runtime_sweep(&manager);
	check(slot->pid == 0 && !slot->lease && vm->state == VMMGR_EMPTY &&
		      released == released_before + 1 && release_saw_guest_exit &&
		      !slot->stopped && !slot->guest_exit,
	      "waitpid-first terminal fact releases its lease and VM");
	check(!vmmgr_server_close(&manager),
	      "close real waitpid guest-exit regression fixture");
}

static void dead_worker_unknown_stop_test(void)
{
	struct vmmgr_hooks hooks = {
		.contained = true, .peer_live = peer,
		.prepare = prepare, .release = release, .data = &manager,
	};
	char service[128];
	struct vmmgr_worker *slot;
	struct vmmgr_vm *vm;

	snprintf(service, sizeof(service), "/test/vmmgrd-unknown-stop/%d", getpid());
	check(!vmmgr_server_open(&manager, service, &hooks),
	      "publish unknown WorkerStopped cleanup fixture");
	if (manager.bus < 0)
		return;
	manager.runtime = true;
	slot = &manager.workers[0];
	vm = &manager.manager.vms[0];
	*slot = (struct vmmgr_worker){
		.lease = 93, .instance = 9003, .link = -1,
		.dead = true, .stopped = true,
	};
	*vm = (struct vmmgr_vm){
		.instance = slot->instance, .revision = 1,
		.creator = { .process = slot->lease },
		.state = VMMGR_CREATING,
	};
	vmmgr_runtime_sweep(&manager);
	check(!slot->lease && vm->state == VMMGR_EMPTY,
	      "dead owner with an unknown stop reason releases a creating VM");
	check(!vmmgr_server_close(&manager),
	      "close unknown WorkerStopped cleanup fixture");
}

static void busy_guest_fact_test(void)
{
	struct vmmgr_hooks hooks = {
		.contained = true, .peer_live = peer,
		.prepare = prepare, .release = release, .data = &manager,
	};
	char service[128];
	struct vmmgr_worker *slot;
	struct vmmgr_vm *vm;

	snprintf(service, sizeof(service), "/test/vmmgrd-busy-fact/%d", getpid());
	check(!vmmgr_server_open(&manager, service, &hooks),
	      "publish busy guest-fact cleanup fixture");
	if (manager.bus < 0)
		return;
	manager.runtime = true;
	slot = &manager.workers[0];
	vm = &manager.manager.vms[0];
	*slot = (struct vmmgr_worker){
		.lease = 94, .instance = 9004, .link = -1,
		.stopped = true, .guest_exit = true,
	};
	*vm = (struct vmmgr_vm){
		.instance = slot->instance, .revision = 1,
		.creator = { .process = slot->lease },
		.state = VMMGR_RUNNING, .busy = true, .prepared = true,
	};
	release_saw_guest_exit = false;
	/* The owner dies while the VM operation is already busy. */
	slot->dead = true;
	vmmgr_runtime_sweep(&manager);
	check(slot->lease && slot->guest_exit && vm->busy && vm->retired,
	      "busy VM retains its guest-exit fact until the operation settles");
	check(vmmgr_poll_timeout(&manager) < 0,
	      "busy dead lease blocks without spinning");
	vm->busy = false;
	vmmgr_runtime_sweep(&manager);
	check(!slot->lease && vm->state == VMMGR_EMPTY &&
		      release_saw_guest_exit,
		  "settled busy VM applies its guest-exit fact before revoke");
	check(!vmmgr_server_close(&manager),
	      "close busy guest-fact cleanup fixture");
}

static void quarantined_dead_worker_test(void)
{
	struct vmmgr_hooks hooks = {
		.contained = true, .peer_live = peer,
		.prepare = prepare, .release = release, .data = &manager,
	};
	char service[128];
	struct vmmgr_worker *slot;
	struct vmmgr_vm *vm;

	snprintf(service, sizeof(service), "/test/vmmgrd-quarantine/%d", getpid());
	check(!vmmgr_server_open(&manager, service, &hooks),
	      "publish quarantined dead-worker fixture");
	if (manager.bus < 0)
		return;
	manager.runtime = true;
	slot = &manager.workers[0];
	vm = &manager.manager.vms[0];
	*slot = (struct vmmgr_worker){
		.lease = 95, .instance = 9005, .link = -1,
		.stopped = true,
	};
	*vm = (struct vmmgr_vm){
		.instance = slot->instance, .revision = 1,
		.creator = { .process = slot->lease },
		.state = VMMGR_RUNNING, .prepared = true,
	};
	/* The owner dies while release is parked behind the quarantine. */
	slot->dead = true;
	fd_release_fault = true;
	vmmgr_runtime_sweep(&manager);
	check(slot->lease && slot->dead &&
		      vm->state == VMMGR_QUARANTINED,
	      "failed release parks a dead quarantined lease");
	check(vmmgr_poll_timeout(&manager) < 0,
	      "quarantined dead lease blocks without spinning");
	manager.operations[0].id = 1;
	manager.operations[0].waiting = (ipcbus_call *)(uintptr_t)1;
	manager.operations[0].resume_deadline_ns = vmmgr_now_ns() + 50;
	check(vmmgr_poll_timeout(&manager) >= 0 &&
		      vmmgr_poll_timeout(&manager) <= 50,
	      "parked quarantine preserves a waiting Create deadline");
	manager.operations[0].resume_deadline_ns = vmmgr_now_ns() - 1;
	check(vmmgr_poll_timeout(&manager) == 0,
	      "parked quarantine wakes an expired Create deadline");
	memset(&manager.operations[0], 0, sizeof(manager.operations[0]));
	fd_release_fault = false;
	vmmgr_runtime_sweep(&manager);
	check(!slot->lease && vm->state == VMMGR_EMPTY,
	      "quarantined lease recovers on a later event");
	check(!vmmgr_server_close(&manager),
	      "close quarantined dead-worker fixture");
}

static void owner_death_during_quarantine_test(void)
{
	struct vmmgr_hooks hooks = {
		.contained = true, .peer_live = peer,
		.prepare = prepare, .release = release, .data = &manager,
	};
	char service[128];
	struct vmmgr_worker *slot;
	struct vmmgr_vm *vm;

	snprintf(service, sizeof(service), "/test/vmmgrd-quarantine-park/%d",
		 getpid());
	check(!vmmgr_server_open(&manager, service, &hooks),
	      "publish owner-death quarantine fixture");
	if (manager.bus < 0)
		return;
	manager.runtime = true;
	slot = &manager.workers[0];
	vm = &manager.manager.vms[0];
	*slot = (struct vmmgr_worker){
		.lease = 96, .instance = 9006, .link = -1,
		.stopped = true,
	};
	*vm = (struct vmmgr_vm){
		.instance = slot->instance, .revision = 1,
		.creator = { .process = slot->lease },
		.state = VMMGR_RUNNING, .prepared = true,
	};
	fd_release_fault = true;
	check(vmmgr_revoke(&manager.manager, slot->lease, 0) == EIO &&
		      slot->lease && !slot->dead &&
		      vm->state == VMMGR_QUARANTINED,
	      "failed release parks a live owner's VM");
	/* The owner dies after the VM is parked in quarantine. */
	slot->dead = true;
	manager.operations[0].id = 1;
	manager.operations[0].waiting = (ipcbus_call *)(uintptr_t)1;
	manager.operations[0].resume_deadline_ns = vmmgr_now_ns() + 50;
	check(vmmgr_poll_timeout(&manager) >= 0 &&
		      vmmgr_poll_timeout(&manager) <= 50,
	      "owner death during quarantine keeps a waiting Create deadline");
	manager.operations[0].resume_deadline_ns = vmmgr_now_ns() - 1;
	check(vmmgr_poll_timeout(&manager) == 0,
	      "owner death during quarantine wakes an expired Create deadline");
	memset(&manager.operations[0], 0, sizeof(manager.operations[0]));
	fd_release_fault = false;
	vmmgr_runtime_sweep(&manager);
	check(!slot->lease && vm->state == VMMGR_EMPTY,
	      "owner death during quarantine recovers its parked lease");
	check(!vmmgr_server_close(&manager),
	      "close owner-death quarantine fixture");
}

static void create_tests(int bus)
{
	struct vmmgr_hooks hooks = {
		.contained = true, .peer_live = peer,
		.prepare = prepare, .release = release, .data = &manager,
	};
	char service[128];

	snprintf(service, sizeof(service), "/test/vmmgrd-create/%d", getpid());
	check(!vmmgr_server_open(&manager, service, &hooks),
	      "publish manager for actual Create fault injection");
	if (manager.bus < 0)
		return;
	manager.runtime = true;
	manager.platform.generation = 1;
	manager.platform.max_vcpus = 1;
	manager.platform.max_memory_size = 2 * VMMGR_MIB;
	int image = memfd_create("owner-image", MFD_CLOEXEC);
	uint32_t instruction = 0;

	check(image >= 0 && write(image, &instruction, sizeof(instruction)) ==
	      sizeof(instruction), "prepare regular image descriptor");
	if (image < 0)
		goto out;
	for (unsigned int stage = 0; stage < 2; stage++) {
		after_prepare = stage;
		injected = stage ? NONE : NEGATIVE;
		ipcbus_value *args = create_args(image);
		unsigned int count = prepared;

		int error = invoke(bus, service, "Create", args);
		unsigned int live_leases = 0;

		for (unsigned int i = 0; i < VMMGR_MAX_VMS; i++)
			if (manager.workers[i].lease && !manager.workers[i].dead &&
			    manager.workers[i].connection == ipcbus_bus_id(bus))
				live_leases++;
		check(error == -EAGAIN && live_leases == 1,
		      "Create List failure returns EAGAIN without killing its lease");
		uint64_t retained = created;
		struct vmmgr_totals totals;

		vmmgr_totals(&manager.manager, NULL, &totals);
		check(totals.vms == stage && prepared == count + stage &&
		      released == count && (!stage || retained),
		      "unknown Create preserves exactly its prepared VM and resources");
		if (!stage) {
			ipcbus_value *pending = create_args(image);

			vmmgr_string(pending, "request", "pending-limit");
			check(invoke(bus, service, "Create", pending) == -EAGAIN,
			      "a second pending lease remains retryable");
			vmmgr_string(pending, "request", "pending-overflow");
			check(invoke(bus, service, "Create", pending) == -ENOSPC,
			      "pending leases obey the per-uid VM admission bound");
			for (unsigned int i = 0; i < VMMGR_HISTORY; i++) {
				struct vmmgr_operation *op = &manager.operations[i];

				if (op->id && !strcmp(op->request, "pending-limit"))
					op->completed_ns = vmmgr_now_ns() - UINT64_C(60000000000);
			}
			vmmgr_operations_prune(&manager);
			unsigned int leases = 0;

			for (unsigned int i = 0; i < VMMGR_MAX_VMS; i++)
				leases += !!manager.workers[i].lease;
			check(leases == 1 && !prepared && !released,
			      "expired unknown request releases only its unprepared lease");
			ipcbus_value_free(pending);
		}
		if (stage && retained) {
			static const char *const methods[] = {
				"Start", "Stop", "Destroy", "Console",
			};
			char target[192];
			struct vmmgr_vm *before = malloc(sizeof(*before));
			struct vmmgr_vm *after = malloc(sizeof(*after));

			check(before && after, "allocate control state snapshots");
			if (before && after) {
				vmmgr_get(&manager.manager, 0, manager.manager.epoch,
					   retained, before);
				snprintf(target, sizeof(target), "%s/vms/%llu", service,
					 (unsigned long long)retained);
				for (unsigned int i = 0; i < ARRAY_SIZE(methods); i++) {
					ipcbus_value *control = vmmgr_args();

					vmmgr_int(control, "epoch", manager.manager.epoch);
					vmmgr_int(control, "instance", retained);
					vmmgr_string(control, "request", methods[i]);
					if (!i)
						vmmgr_int(control, "expected_revision", before->revision);
					check(invoke(bus, target, methods[i], control) == -EAGAIN,
					      "every VM control reports failed List as EAGAIN");
					ipcbus_value_free(control);
				}
				vmmgr_get(&manager.manager, 0, manager.manager.epoch,
					   retained, after);
				check(!memcmp(before, after, sizeof(*before)) &&
				      released == count,
				      "failed List controls preserve VM state, revision and lease");
				injected = NONE;
				after_prepare = false;
				int link = -1;

				for (unsigned int i = 0; i < VMMGR_MAX_VMS; i++)
					if (manager.workers[i].instance == retained)
						link = manager.workers[i].link;
				ipcbus_death_refresh(link);
				uint64_t end = millis() + 1000;

				while (ipcbus_death_status(link) == EINPROGRESS && millis() < end) {
					ipcbus_poll(bus, 0);
					ipcbus_poll(manager.bus, 0);
				}
				check(!ipcbus_death_status(link), "recover owner before Create commits");
				for (unsigned int i = 0; i < ARRAY_SIZE(methods); i++) {
					if (!strcmp(methods[i], "Destroy"))
						continue;
					ipcbus_value *control = vmmgr_args();

					vmmgr_int(control, "epoch", manager.manager.epoch);
					vmmgr_int(control, "instance", retained);
					vmmgr_string(control, "request", methods[i]);
					if (!i)
						vmmgr_int(control, "expected_revision", before->revision);
					check(invoke(bus, target, methods[i], control) == -EBUSY,
					      "controls cannot alter a CREATING VM before retry commits");
					ipcbus_value_free(control);
				}
				vmmgr_get(&manager.manager, 0, manager.manager.epoch, retained, after);
				check(!memcmp(before, after, sizeof(*before)) && released == count,
				      "pending controls preserve reservations and revision after owner recovery");
			}
			free(before);
			free(after);
		}
		injected = NONE;
		after_prepare = false;
		check(invoke(bus, service, "Create", args) == 0 && created &&
		      (!stage || created == retained) && prepared == count + 1,
		      "same-request retry commits one VM without duplicate preparation");
		uint64_t instance = created;

		check(invoke(bus, service, "Create", args) == 0 &&
		      created == instance && prepared == count + 1,
		      "completed Create remains idempotent after query recovery");
		check(!vmmgr_destroy(&manager.manager, 0, manager.manager.epoch,
				     instance), "recovered VM remains destroyable");
		ipcbus_value_free(args);
	}
	for (lookup_outcome = 0; lookup_outcome < 4; lookup_outcome++) {
		ipcbus_value *args = create_args(image);
		char request[32];
		unsigned int count = prepared, drops = released;

		snprintf(request, sizeof(request), "core-pending-%u", lookup_outcome);
		vmmgr_string(args, "request", request);
		pause_initial = true;
		pending_observed = false;
		int error = invoke(bus, service, "Create", args);

		check(pending_observed,
		      "initial core lookup preserves CREATING, operation, lease and image until callback");
		check(error == (lookup_outcome == 1 || lookup_outcome == 3 ? -EAGAIN :
				lookup_outcome == 2 ? -ESRCH : 0),
		      "Create callback distinguishes alive, unknown and authoritative death");
		uint64_t retained = created;
		struct vmmgr_totals totals;

		vmmgr_totals(&manager.manager, NULL, &totals);
		check(released == drops && totals.vms == (lookup_outcome != 2) &&
		      prepared == count + !lookup_outcome,
		      "callback only rolls back an authoritative dead reservation");
		if (lookup_outcome == 3) {
			for (unsigned int i = 0; i < VMMGR_HISTORY; i++) {
				struct vmmgr_operation *op = &manager.operations[i];

				if (op->id && !strcmp(op->request, request))
					op->completed_ns = vmmgr_now_ns() - UINT64_C(60000000000);
			}
			vmmgr_operations_prune(&manager);
			vmmgr_totals(&manager.manager, NULL, &totals);
			check(!totals.vms && !totals.memory && released == drops,
			      "expired unprepared Create releases its reservation and lease");
		}
		if (lookup_outcome == 2) {
			check(invoke(bus, service, "Create", args) == -ESRCH &&
			      prepared == count && released == drops,
			      "retry of authoritative failure returns its recorded result");
			vmmgr_string(args, "request", "core-dead-retry");
		}
		check(!invoke(bus, service, "Create", args) && created &&
		      (lookup_outcome >= 2 || created == retained) &&
		      prepared == count + 1,
		      "callback recovery or new request after death prepares exactly one VM");
		check(!invoke(bus, service, "Create", args) &&
		      prepared == count + 1,
		      "callback completion retry never duplicates worker preparation");
		check(!vmmgr_destroy(&manager.manager, 0, manager.manager.epoch,
				     created), "destroy VM after initial core continuation");
		ipcbus_value_free(args);
	}
	close(image);
out:
	injected = NONE;
	check(!vmmgr_server_close(&manager), "close fault-injection manager");
}

static void deferred_create_fd_test(int bus)
{
	struct vmmgr_hooks hooks = {
		.contained = true, .peer_live = peer,
		.prepare = prepare, .release = release, .data = &manager,
	};
	struct rlimit saved;
	char service[128];
	int image = -1, held = -1;
	bool limited = false;
	unsigned int prepared_before = prepared;
	unsigned int released_before = released;
	struct deferred_answer first = { 0 }, second = { 0 };
	ipcbus_value *first_args, *second_args;
	uint64_t end;

	snprintf(service, sizeof(service), "/test/vmmgrd-deferred/%d", getpid());
	check(!vmmgr_server_open(&manager, service, &hooks),
	      "publish manager for deferred Create FD test");
	if (manager.bus < 0)
		return;
	manager.runtime = true;
	manager.platform.generation = 1;
	manager.platform.max_vcpus = 1;
	manager.platform.max_memory_size = 2 * VMMGR_MIB;
	fd_release_fault = false;
	release_failures = 0;
	image = memfd_create("deferred-image", MFD_CLOEXEC);
	check(image >= 0 && write(image, &(uint32_t){ 0 }, sizeof(uint32_t)) ==
		      sizeof(uint32_t),
	      "prepare deferred Create image descriptor");
	if (image < 0)
		goto out;
	injected = HELD;
	delayed_count = 0;
	first_args = create_args(image);
	second_args = create_args(image);
	vmmgr_string(first_args, "request", "deferred-fd-1");
	vmmgr_string(second_args, "request", "deferred-fd-2");
	int first_call = ipcbus_call_method_async(bus, service, "Create",
						 first_args, 3000, deferred_answered,
						 &first);
	int second_call = ipcbus_call_method_async(bus, service, "Create",
						  second_args, 3000, deferred_answered,
						  &second);
	ipcbus_value_free(first_args);
	ipcbus_value_free(second_args);
	end = millis() + 2500;
	while (first_call >= 0 && second_call >= 0 && delayed_count < 2 &&
		       millis() < end) {
		ipcbus_poll(bus, 0);
		ipcbus_poll(manager.bus, 0);
		vmmgr_runtime_sweep(&manager);
	}
	check(first_call >= 0 && second_call >= 0 && delayed_count == 2,
	      "queue several Creates behind one owner lookup");
	manager.test_force_owner_live = true;
	held = constrain_fd_table(&saved);
	limited = held >= 0;
	check(held >= 0, "constrain manager FD capacity after deferred admission");
	fd_release_fault = true;
	vmmgr_runtime_sweep(&manager);
	end = millis() + 3000;
	while ((!first.done || !second.done) && millis() < end) {
		ipcbus_poll(bus, 0);
		ipcbus_poll(manager.bus, 0);
		vmmgr_runtime_sweep(&manager);
	}
	if (held >= 0)
		close(held);
	if (limited)
		(void)setrlimit(RLIMIT_NOFILE, &saved);
	held = -1;
	fd_release_fault = false;
	manager.test_force_owner_live = true;
	unsigned int quarantined = 0, pending_leases = 0;
	for (unsigned int i = 0; i < VMMGR_MAX_VMS; i++) {
		quarantined += manager.manager.vms[i].state == VMMGR_QUARANTINED;
		pending_leases += !!manager.workers[i].lease &&
			!manager.workers[i].instance;
	}
	struct vmmgr_totals totals;
	vmmgr_totals(&manager.manager, NULL, &totals);
	check(first.done && second.done && first.status == -EAGAIN &&
		      second.status == -EAGAIN && !quarantined && !release_failures &&
		      pending_leases == 2 && !totals.vms &&
		      prepared == prepared_before && released == released_before,
	      "deferred Creates fail closed with EAGAIN before resource preparation");
	if (first.done && first.status == -EAGAIN) {
		ipcbus_value *retry = create_args(image);

		vmmgr_string(retry, "request", "deferred-fd-1");
		int result = invoke(bus, service, "Create", retry);
		uint64_t instance = created;

		check(result == 0 && instance,
		      "first deferred Create recovers after FD capacity returns");
		if (instance)
			(void)vmmgr_destroy(&manager.manager, 0, manager.manager.epoch,
					    instance);
		ipcbus_value_free(retry);
	}
	if (second.done && second.status == -EAGAIN) {
		ipcbus_value *retry = create_args(image);

		vmmgr_string(retry, "request", "deferred-fd-2");
		int result = invoke(bus, service, "Create", retry);
		uint64_t instance = created;

		check(result == 0 && instance,
		      "second deferred Create recovers after FD capacity returns");
		if (instance)
			(void)vmmgr_destroy(&manager.manager, 0, manager.manager.epoch,
				    instance);
		ipcbus_value_free(retry);
	}
	/* Keep an unprepared CREATING instance after the first owner check,
	 * then constrain descriptors before the retained-instance recheck. */
	{
		struct deferred_answer existing = { 0 };
		struct rlimit existing_saved;
		int existing_held = -1;
		bool existing_limited = false;
		bool existing_pending = false;
		ipcbus_value *args = create_args(image);

		vmmgr_string(args, "request", "deferred-existing");
		injected = NONE;
		delayed_count = 0;
		pause_initial = true;
		manager.test_force_owner_live = false;
		int call = ipcbus_call_method_async(bus, service, "Create", args,
							3000, deferred_answered, &existing);
		ipcbus_value_free(args);
		end = millis() + 3000;
		while (call >= 0 && !existing_pending && millis() < end) {
			ipcbus_poll(bus, 0);
			ipcbus_poll(manager.bus, 0);
			vmmgr_runtime_sweep(&manager);
			for (unsigned int i = 0; i < VMMGR_HISTORY; i++) {
				struct vmmgr_operation *op = &manager.operations[i];

				if (!op->id || strcmp(op->request, "deferred-existing") ||
				    !op->waiting || !op->instance)
					continue;
				for (unsigned int j = 0; j < VMMGR_MAX_VMS; j++) {
					struct vmmgr_vm *vm = &manager.manager.vms[j];

					if (vm->instance == op->instance &&
					    vm->state == VMMGR_CREATING && !vm->prepared &&
					    !vm->publishing)
						existing_pending = true;
				}
			}
		}
		check(call >= 0 && existing_pending && !existing.done,
		      "retain an unprepared CREATING instance before recheck");
		lookup_outcome = 0;
		answer_lookup(bus);
		for (unsigned int attempt = 0; attempt < 200; attempt++) {
			bool ready = true;

			ipcbus_poll(bus, 0);
			for (unsigned int i = 0; i < VMMGR_MAX_VMS; i++)
				if (manager.workers[i].lease &&
				    ipcbus_death_status(manager.workers[i].link))
					ready = false;
			if (ready)
				break;
		}
		unsigned int existing_prepared = prepared;
		release_failures = 0;
		manager.test_force_owner_live = true;
		manager.test_fd_headroom_fail = true;
		existing_held = constrain_fd_table(&existing_saved);
		existing_limited = existing_held >= 0;
		check(existing_limited,
		      "constrain manager FD capacity before existing-instance recheck");
		fd_release_fault = true;
		vmmgr_runtime_sweep(&manager);
		end = millis() + 3000;
		while (!existing.done && millis() < end) {
			ipcbus_poll(bus, 0);
			ipcbus_poll(manager.bus, 0);
			vmmgr_runtime_sweep(&manager);
		}
		if (existing_held >= 0)
			close(existing_held);
		if (existing_limited)
			(void)setrlimit(RLIMIT_NOFILE, &existing_saved);
		existing_held = -1;
		fd_release_fault = false;
		unsigned int existing_quarantine = 0;
		struct vmmgr_totals existing_totals;

		vmmgr_totals(&manager.manager, NULL, &existing_totals);
		for (unsigned int i = 0; i < VMMGR_MAX_VMS; i++)
			existing_quarantine +=
				manager.manager.vms[i].state == VMMGR_QUARANTINED;
		check(existing.done && existing.status == -EAGAIN &&
			      !existing_quarantine && !release_failures &&
			      prepared == existing_prepared &&
			      existing_totals.vms == 1,
		      "existing-instance resume returns EAGAIN without quarantine");
		if (existing.done && existing.status == -EAGAIN) {
			ipcbus_value *retry = create_args(image);

			vmmgr_string(retry, "request", "deferred-existing");
			int result = invoke(bus, service, "Create", retry);
			uint64_t instance = created;

			check(result == 0 && instance,
			      "existing-instance Create recovers after FD capacity returns");
			if (instance)
				(void)vmmgr_destroy(&manager.manager, 0,
						    manager.manager.epoch, instance);
			ipcbus_value_free(retry);
		}
		pause_initial = false;
		injected = NONE;
	}
	/* A red implementation may have left a quarantined VM behind. */
	fd_release_fault = false;
	for (unsigned int i = 0; i < VMMGR_MAX_VMS; i++)
		if (manager.manager.vms[i].state == VMMGR_QUARANTINED)
			(void)vmmgr_destroy(&manager.manager, 0, manager.manager.epoch,
					manager.manager.vms[i].instance);
	if (image >= 0)
		close(image);
out:
	if (held >= 0)
		close(held);
	if (limited)
		(void)setrlimit(RLIMIT_NOFILE, &saved);
	fd_release_fault = false;
	manager.test_force_owner_live = false;
	manager.test_fd_headroom_fail = false;
	for (unsigned int i = 0; i < delayed_count; i++)
		delayed[i] = NULL;
	delayed_count = 0;
	injected = NONE;
	check(!vmmgr_server_close(&manager), "close deferred Create FD manager");
}

static void deferred_owner_error_test(int bus)
{
	struct vmmgr_hooks hooks = {
		.contained = true, .peer_live = peer,
		.prepare = prepare, .release = release, .data = &manager,
	};
	struct deferred_answer answer = { 0 };
	char service[128];
	int image = -1;
	uint64_t end;
	unsigned int lookups = 0;
	unsigned int prepared_before = prepared;

	snprintf(service, sizeof(service), "/test/vmmgrd-eagain/%d", getpid());
	check(!vmmgr_server_open(&manager, service, &hooks),
	      "publish manager for repeated owner error test");
	if (manager.bus < 0)
		return;
	manager.runtime = true;
	manager.platform.generation = 1;
	manager.platform.max_vcpus = 1;
	manager.platform.max_memory_size = 2 * VMMGR_MIB;
	image = memfd_create("owner-eagain-image", MFD_CLOEXEC);
	check(image >= 0 && write(image, &(uint32_t){ 0 }, sizeof(uint32_t)) ==
		      sizeof(uint32_t),
	      "prepare repeated owner error image descriptor");
	if (image < 0)
		goto out;
	after_prepare = false;
	pause_initial = false;
	lookup_outcome = 1;
	delayed_count = 0;
	injected = HELD;
	ipcbus_value *args = create_args(image);

	vmmgr_string(args, "request", "repeated-owner-error");
	int call = ipcbus_call_method_async(bus, service, "Create", args, 4000,
					    deferred_answered, &answer);
	ipcbus_value_free(args);
	end = millis() + 3500;
	while (call >= 0 && !answer.done && millis() < end) {
		ipcbus_poll(bus, 0);
		ipcbus_poll(manager.bus, 0);
		vmmgr_runtime_sweep(&manager);
		if (delayed_count) {
			answer_lookup(bus);
			lookups++;
			if (!answer.done) {
				int link = -1;

				for (unsigned int i = 0; i < VMMGR_MAX_VMS; i++)
					if (manager.workers[i].lease)
						link = manager.workers[i].link;
				if (link >= 0) {
					injected = HELD;
					(void)ipcbus_death_refresh(link);
				}
			}
		}
	}
	if (delayed_count) {
		lookup_outcome = 0;
		answer_lookup(bus);
	}
	check(answer.done && answer.status == -EAGAIN && lookups > 1,
	      "repeated unknown owner lookups end with a bounded EAGAIN reply");
	if (answer.done && answer.status == -EAGAIN) {
		ipcbus_value *retry = create_args(image);

		injected = NONE;
		lookup_outcome = 0;
		vmmgr_string(retry, "request", "repeated-owner-error");
		int result = invoke(bus, service, "Create", retry);
		uint64_t instance = created;

		check(result == 0 && instance && prepared == prepared_before + 1,
		      "bounded deferred Create retries after owner recovery");
		if (instance)
			(void)vmmgr_destroy(&manager.manager, 0,
					    manager.manager.epoch, instance);
		ipcbus_value_free(retry);
	}
	if (image >= 0)
		close(image);
out:
	after_prepare = false;
	pause_initial = false;
	delayed_count = 0;
	injected = NONE;
	check(!vmmgr_server_close(&manager),
	      "close repeated owner error manager");
}

int main(void)
{
	int bus = ipcbus_create();

	snprintf(path, sizeof(path), "/test/vmmgrd-owner/%d", getpid());
	check(bus >= 0, "open owner lookup test bus");
	if (bus < 0)
		return 1;
	int member = ipcbus_create_method(bus, path, "Alive", method, NULL);
	int fault = ipcbus_create_method(bus, path, "Fault", method, &injected);

	check(member >= 0 && fault >= 0, "publish List failure fixture");
	if (member < 0 || fault < 0)
		goto out;
	create_tests(bus);
	deferred_create_fd_test(bus);
	deferred_owner_error_test(bus);
	pending_exit_after_stop_test();
	pending_exit_after_waitpid_test();
	dead_worker_unknown_stop_test();
	busy_guest_fact_test();
	quarantined_dead_worker_test();
	owner_death_during_quarantine_test();
out:
	injected = NONE;
	ipcbus_destroy(bus);
	printf("vmmgrd owner: %u passed, %u failed\n", passed, failed);
	return failed ? 1 : 0;
}
