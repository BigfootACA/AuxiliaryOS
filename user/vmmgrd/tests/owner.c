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
#include <unistd.h>

enum fault { NONE, NEGATIVE, HELD };
static enum fault injected;
static char path[128];
static unsigned int passed, failed;
static struct vmmgr_server manager;
static unsigned int prepared, released;
static bool after_prepare, replied;
static int response;
static uint64_t created;
static bool pause_initial, pending_observed;
static unsigned int lookup_outcome;
static ipcbus_call *delayed;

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
		delayed = ipcbus_defer(call);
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
	if (!delayed)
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
	ipcbus_reply(delayed, lookup_outcome == 1 || lookup_outcome == 3 ? -EIO : 0,
		     value);
	ipcbus_value_free(value);
	delayed = NULL;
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
out:
	injected = NONE;
	ipcbus_destroy(bus);
	printf("vmmgrd owner: %u passed, %u failed\n", passed, failed);
	return failed ? 1 : 0;
}
