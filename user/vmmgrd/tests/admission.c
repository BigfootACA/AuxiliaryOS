// SPDX-License-Identifier: LGPL-3.0-or-later
#include "../vmmgrd.h"
#include <errno.h>
#include <limits.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

enum fault {
	NO_FAULT, PREPARE_FAIL, PUBLISH_FAIL, UPDATE_FAIL, RELEASE_FAIL,
	DEAD_BEFORE, DEAD_AFTER, REVOKE_PREPARE,
	OWNER_UNKNOWN, OWNER_UNKNOWN_AFTER, OWNER_PENDING,
};

struct fixture {
	struct vmmgr manager;
	enum fault fault;
	unsigned int checks, prepared, released, published, unpublished, live;
	int resources, objects;
};

static unsigned int passed, failed;

static void check(bool ok, const char *name)
{
	if (ok)
		passed++;
	else {
		failed++;
		fprintf(stderr, "vmmgrd admission: FAIL: %s\n", name);
	}
}

static int peer_live(void *data, const struct vmmgr_caller *caller)
{
	struct fixture *f = data;
	unsigned int n = __atomic_add_fetch(&f->live, 1, __ATOMIC_SEQ_CST);

	(void)caller;
	if (f->fault == OWNER_PENDING)
		return EINPROGRESS;
	if (f->fault == OWNER_UNKNOWN || (f->fault == OWNER_UNKNOWN_AFTER && n == 2))
		return EAGAIN;
	return f->fault == DEAD_BEFORE || (f->fault == DEAD_AFTER && n == 2) ? ESRCH : 0;
}

static int prepare(void *data, const struct vmmgr_vm *vm)
{
	struct fixture *f = data;
	struct vmmgr_totals totals;

	__atomic_add_fetch(&f->prepared, 1, __ATOMIC_SEQ_CST);
	__atomic_add_fetch(&f->resources, 1, __ATOMIC_SEQ_CST);
	vmmgr_totals(&f->manager, &vm->creator.uid, &totals);
	if (totals.vms && totals.vms <= 2 && totals.cpus <= 4 &&
	    totals.memory <= VMMGR_UID_MEMORY)
		__atomic_add_fetch(&f->checks, 1, __ATOMIC_SEQ_CST);
	if (f->fault == REVOKE_PREPARE)
		vmmgr_revoke(&f->manager, vm->creator.process, 0);
	return f->fault == PREPARE_FAIL ? EIO : 0;
}

static int release(void *data, const struct vmmgr_vm *vm)
{
	struct fixture *f = data;

	(void)vm;
	if (f->fault == RELEASE_FAIL)
		return EBUSY;
	__atomic_add_fetch(&f->released, 1, __ATOMIC_SEQ_CST);
	__atomic_sub_fetch(&f->resources, 1, __ATOMIC_SEQ_CST);
	return 0;
}

static int publish(void *data, const struct vmmgr_vm *vm)
{
	struct fixture *f = data;

	(void)vm;
	__atomic_add_fetch(&f->published, 1, __ATOMIC_SEQ_CST);
	__atomic_add_fetch(&f->objects, 1, __ATOMIC_SEQ_CST);
	return f->fault == PUBLISH_FAIL ? ENOMEM : 0;
}

static int update(void *data, const struct vmmgr_vm *vm)
{
	struct fixture *f = data;

	(void)vm;
	return f->fault == UPDATE_FAIL ? ENOMEM : 0;
}

static void unpublish(void *data, const struct vmmgr_vm *vm)
{
	struct fixture *f = data;

	(void)vm;
	__atomic_add_fetch(&f->unpublished, 1, __ATOMIC_SEQ_CST);
	__atomic_sub_fetch(&f->objects, 1, __ATOMIC_SEQ_CST);
}

static void init(struct fixture *f)
{
	struct vmmgr_hooks hooks = {
		.contained = true, .peer_live = peer_live,
		.prepare = prepare, .release = release,
		.publish = publish, .update = update, .unpublish = unpublish,
		.data = f, .objects = f,
	};

	memset(f, 0, sizeof(*f));
	check(!vmmgr_init(&f->manager, 100, &hooks), "initialize fixture");
	f->manager.allowed_count = VMMGR_MAX_CLIENTS;
	for (unsigned int i = 0; i < VMMGR_MAX_CLIENTS; i++)
		f->manager.allowed[i] = 1000 + i;
}

static struct vmmgr_caller caller(unsigned int n)
{
	return (struct vmmgr_caller) {
		.uid = 1000 + n, .process = 10 + n,
		.connection = 20 + n, .initial_userns = true,
	};
}

static struct vmmgr_request request(void)
{
	return (struct vmmgr_request) {
		.name = "guest", .ram = 2 * VMMGR_MIB,
		.memory = 68 * VMMGR_MIB, .cpus = 1,
		.pids = 32, .quota_us = 100000,
	};
}

static void finish(struct fixture *f)
{
	struct vmmgr_totals totals;

	vmmgr_totals(&f->manager, NULL, &totals);
	check(!totals.vms && !totals.cpus && !totals.memory &&
	      !f->resources && !f->objects, "all ownership and reservations drained");
	check(!vmmgr_fini(&f->manager), "destroy fixture mutex");
}

static void test_faults(void)
{
	static struct fixture f;
	struct vmmgr_caller who = caller(0);
	struct vmmgr_request r = request();
	uint64_t instance;

	for (unsigned int fault = PREPARE_FAIL; fault <= REVOKE_PREPARE; fault++) {
		int expected = fault == PREPARE_FAIL ? EIO :
			fault == PUBLISH_FAIL || fault == UPDATE_FAIL ? ENOMEM : ESRCH;

		if (fault == RELEASE_FAIL)
			continue;
		init(&f);
		f.fault = fault;
		check(vmmgr_create(&f.manager, &who, &r, &instance) == expected &&
		      !instance, "injected failure never returns a committed VM");
		check(f.prepared == f.released && f.published == f.unpublished,
		      "partial prepare/publication unwinds exactly once");
		check(!vmmgr_revoke(&f.manager, who.process, 0),
		      "duplicate loss notification is harmless");
		finish(&f);
	}
}

static void test_owner_unknown(void)
{
	static struct fixture f;
	struct vmmgr_caller who = caller(0);
	struct vmmgr_request r = request();
	uint64_t instance;

	for (unsigned int pending = 0; pending < 2; pending++) {
		struct vmmgr_vm vm;
		struct vmmgr_totals totals;

		init(&f);
		f.fault = pending ? OWNER_PENDING : OWNER_UNKNOWN;
		check(vmmgr_create(&f.manager, &who, &r, &instance) == EAGAIN &&
		      instance, "initial unknown retains a retryable VM identity");
		uint64_t retained = instance;

		vmmgr_totals(&f.manager, NULL, &totals);
		check(!vmmgr_get(&f.manager, who.uid, 100, instance, &vm) &&
		      vm.state == VMMGR_CREATING && !vm.busy && !vm.retired &&
		      totals.vms == 1 && totals.memory == r.memory &&
		      !f.prepared && !f.released,
		      "initial unknown retains CREATING and all admission reservations");
		check(vmmgr_recheck(&f.manager, who.uid, 100, instance) == EAGAIN &&
		      !f.prepared && !f.released && instance == retained,
		      "repeated unknown preserves the same unprepared VM");
		f.fault = NO_FAULT;
		check(!vmmgr_recheck(&f.manager, who.uid, 100, instance) &&
		      !vmmgr_get(&f.manager, who.uid, 100, instance, &vm) &&
		      vm.state == VMMGR_STOPPED && f.prepared == 1 && f.published == 1,
		      "alive owner resumes preparation and publication exactly once");
		check(!vmmgr_recheck(&f.manager, who.uid, 100, instance) &&
		      f.prepared == 1 && f.published == 1,
		      "completed continuation is idempotent");
		check(!vmmgr_destroy(&f.manager, who.uid, 100, instance),
		      "recovered creator still controls its VM");
		finish(&f);
	}
	init(&f);
	f.fault = OWNER_UNKNOWN;
	check(vmmgr_create(&f.manager, &who, &r, &instance) == EAGAIN && instance,
	      "retain reservation before authoritative death");
	f.fault = DEAD_BEFORE;
	check(vmmgr_recheck(&f.manager, who.uid, 100, instance) == ESRCH &&
	      !f.prepared && !f.released,
	      "authoritative death rolls back only the unprepared reservation");
	struct vmmgr_vm vm;

	check(vmmgr_get(&f.manager, who.uid, 100, instance, &vm) == ENOENT,
	      "dead pending instance is removed");
	f.fault = NO_FAULT;
	check(!vmmgr_create(&f.manager, &who, &r, &instance),
	      "new request succeeds after authoritative rollback");
	check(!vmmgr_destroy(&f.manager, who.uid, 100, instance),
	      "destroy after authoritative failure and retry");
	finish(&f);
	init(&f);
	f.fault = OWNER_UNKNOWN_AFTER;
	check(vmmgr_create(&f.manager, &who, &r, &instance) == EAGAIN && instance,
	      "post-prepare unknown retains a retryable VM identity");
	check(instance && !vmmgr_get(&f.manager, who.uid, 100, instance, &vm) &&
	      vm.state == VMMGR_CREATING && !vm.retired && !vm.busy &&
	      f.resources == 1 && !f.released && f.objects == 1,
	      "post-prepare unknown neither destroys nor fails a live VM");
	f.fault = NO_FAULT;
	check(!vmmgr_recheck(&f.manager, who.uid, 100, instance) &&
	      !vmmgr_get(&f.manager, who.uid, 100, instance, &vm) &&
	      vm.state == VMMGR_STOPPED && f.prepared == 1 && f.published == 1,
	      "post-prepare recovery commits without duplicate resources");
	if (instance)
		check(!vmmgr_destroy(&f.manager, who.uid, 100, instance),
		      "retained creator recovers without rebuilding the VM");
	finish(&f);
}

static void test_ownership(void)
{
	static struct fixture f;
	struct vmmgr_caller a = caller(0), b = caller(1);
	struct vmmgr_request r = request();
	struct vmmgr_vm vm;
	uint64_t first, second;

	init(&f);
	check(!vmmgr_create(&f.manager, &a, &r, &first), "create for stamped uid");
	check(f.checks == 1, "reserve before backend prepare");
	check(vmmgr_get(&f.manager, b.uid, 100, first, &vm) == EACCES &&
	      vmmgr_destroy(&f.manager, b.uid, 100, first) == EACCES,
	      "foreign uid cannot inspect or destroy");
	check(vmmgr_get(&f.manager, 0, 100, first, &vm) == EACCES &&
	      vmmgr_destroy(&f.manager, 0, 100, first) == EACCES,
	      "ordinary uid zero has no cross-uid override");
	check(vmmgr_get(&f.manager, a.uid, 99, first, &vm) == ESTALE &&
	      vmmgr_destroy(&f.manager, a.uid, 99, first) == ESTALE,
	      "stale service incarnation cannot control a VM");
	check(!vmmgr_get(&f.manager, a.uid, 100, first, &vm),
	      "same uid can inspect its VM");
	a.process++;
	a.connection++;
	check(!vmmgr_create(&f.manager, &a, &r, &second), "second creator lease");
	check(!vmmgr_revoke(&f.manager, 10, 0) &&
	      vmmgr_get(&f.manager, a.uid, 100, first, &vm) == ENOENT &&
	      !vmmgr_get(&f.manager, a.uid, 100, second, &vm),
	      "process death releases only the originating lease");
	check(!vmmgr_revoke(&f.manager, 0, a.connection),
	      "connection loss uses the same teardown");
	finish(&f);
}

static void test_gates(void)
{
	static struct fixture f;
	struct vmmgr_caller who = caller(0);
	struct vmmgr_request r = request();
	uint64_t instance;

	init(&f);
	f.manager.hooks.peer_live = NULL;
	check(vmmgr_create(&f.manager, &who, &r, &instance) == ENOTSUP,
	      "missing common lifetime primitive keeps creation closed");
	f.manager.hooks.peer_live = peer_live;
	f.manager.hooks.contained = false;
	check(vmmgr_create(&f.manager, &who, &r, &instance) == ENOTSUP,
	      "missing native containment keeps creation closed");
	f.manager.hooks.contained = true;
	who.initial_userns = false;
	check(vmmgr_create(&f.manager, &who, &r, &instance) == EACCES,
	      "noninitial user namespace cannot supply a host uid");
	who.initial_userns = true;
	who.uid = 42;
	check(vmmgr_create(&f.manager, &who, &r, &instance) == EACCES,
	      "client cannot enroll itself in creation policy");
	who = caller(0);
	r.memory = UINT64_MAX;
	check(vmmgr_create(&f.manager, &who, &r, &instance) == ERANGE,
	      "overflow-sized memory is rejected before reservation");
	check(!f.prepared && !f.published, "denials have no backend side effects");
	finish(&f);
}

static void test_quarantine(void)
{
	static struct fixture f;
	struct vmmgr_caller who = caller(0);
	struct vmmgr_request r = request();
	struct vmmgr_vm vm;
	struct vmmgr_totals totals;
	uint64_t instance;

	init(&f);
	check(!vmmgr_create(&f.manager, &who, &r, &instance), "quarantine setup");
	f.fault = RELEASE_FAIL;
	check(vmmgr_destroy(&f.manager, who.uid, 100, instance) == EBUSY &&
	      !vmmgr_get(&f.manager, who.uid, 100, instance, &vm) &&
	      vm.state == VMMGR_QUARANTINED, "unsafe release retains quarantine");
	vmmgr_totals(&f.manager, &who.uid, &totals);
	check(totals.vms == 1 && totals.memory == r.memory &&
	      f.resources == 1 && f.objects == 1,
	      "quarantine retains memory and admission ownership");
	check(vmmgr_fini(&f.manager) == EBUSY,
	      "manager cannot discard a quarantined resource");
	f.fault = NO_FAULT;
	check(!vmmgr_destroy(&f.manager, who.uid, 100, instance),
	      "explicit recovery after backend acknowledges release");
	finish(&f);
}

struct contender {
	struct fixture *fixture;
	struct vmmgr_caller who;
	uint64_t instance;
	int error;
	pthread_barrier_t *gate;
};

static void *admit(void *data)
{
	struct contender *c = data;
	struct vmmgr_request r = request();

	if (c->gate)
		pthread_barrier_wait(c->gate);
	c->error = vmmgr_create(&c->fixture->manager, &c->who, &r, &c->instance);
	return NULL;
}

static void test_admission(void)
{
	static struct fixture f;
	struct contender clients[VMMGR_MAX_CLIENTS];
	pthread_t threads[VMMGR_MAX_CLIENTS];
	pthread_barrier_t gate;
	struct vmmgr_totals totals;
	unsigned int created = 0;

	init(&f);
	int error = pthread_barrier_init(&gate, NULL, VMMGR_MAX_CLIENTS);

	check(!error,
	      "synchronize concurrent admission attempts");
	if (error)
		exit(1);
	for (unsigned int i = 0; i < VMMGR_MAX_CLIENTS; i++) {
		clients[i] = (struct contender) {
			.fixture = &f, .who = caller(i), .gate = &gate,
		};
		int error = pthread_create(&threads[i], NULL, admit, &clients[i]);

		check(!error, "launch admission contender");
		if (error)
			exit(1);
	}
	for (unsigned int i = 0; i < VMMGR_MAX_CLIENTS; i++) {
		pthread_join(threads[i], NULL);
		check(clients[i].error == 0 || clients[i].error == ENOSPC,
		      "concurrent admission returns success or exact budget denial");
		created += !clients[i].error;
	}
	pthread_barrier_destroy(&gate);
	vmmgr_totals(&f.manager, NULL, &totals);
	check(created == 8 && totals.vms == 8 && totals.cpus == 8 &&
	      totals.memory == 8 * 68 * VMMGR_MIB && f.checks == 8,
	      "concurrent creates reserve exactly the aggregate ceiling");
	for (unsigned int i = 0; i < VMMGR_MAX_CLIENTS; i++)
		if (!clients[i].error)
			check(!vmmgr_destroy(&f.manager, clients[i].who.uid, 100,
					     clients[i].instance), "release contender");
	finish(&f);

	init(&f);
	struct vmmgr_caller who = caller(0);
	struct vmmgr_request r = request();
	uint64_t first, second, extra;

	check(!vmmgr_create(&f.manager, &who, &r, &first) &&
	      !vmmgr_create(&f.manager, &who, &r, &second) &&
	      vmmgr_create(&f.manager, &who, &r, &extra) == ENOSPC,
	      "stopped VMs still consume the per-uid reservation");
	check(!vmmgr_revoke(&f.manager, who.process, 0), "drain uid budget");
	finish(&f);
}

static void test_resource_boundaries(void)
{
	static struct fixture f;
	struct vmmgr_request r = request();
	struct vmmgr_caller who;
	uint64_t ids[VMMGR_MAX_VMS], extra;
	struct vmmgr_vm vm;

	init(&f);
	r.ram = 128 * VMMGR_MIB;
	r.memory = VMMGR_VM_MEMORY;
	for (unsigned int i = 0; i < 6; i++) {
		who = caller(i);
		check(!vmmgr_create(&f.manager, &who, &r, &ids[i]),
		      "reserve maximum guest memory for separate uids");
	}
	who = caller(6);
	check(vmmgr_create(&f.manager, &who, &r, &extra) == ENOSPC,
	      "global memory ceiling binds before VM count ceiling");
	for (unsigned int i = 0; i < 6; i++) {
		who = caller(i);
		check(!vmmgr_destroy(&f.manager, who.uid, 100, ids[i]),
		      "release maximum memory reservation");
	}
	finish(&f);
	init(&f);
	r = request();
	r.cpus = 2;
	for (unsigned int i = 0; i < 4; i++) {
		who = caller(i);
		check(!vmmgr_create(&f.manager, &who, &r, &ids[i]),
		      "reserve all global vCPUs");
	}
	who = caller(4);
	check(vmmgr_create(&f.manager, &who, &r, &extra) == ENOSPC,
	      "global vCPU ceiling binds before VM count ceiling");
	for (unsigned int i = 0; i < 4; i++) {
		who = caller(i);
		check(!vmmgr_destroy(&f.manager, who.uid, 100, ids[i]),
		      "release vCPU reservation");
	}
	check(vmmgr_get(&f.manager, 1000, 100, ids[0], &vm) == ENOENT,
	      "retired instance cannot target a new VM");
	finish(&f);
}

int main(void)
{
	test_faults();
	test_owner_unknown();
	test_ownership();
	test_gates();
	test_quarantine();
	test_admission();
	test_resource_boundaries();
	printf("vmmgrd admission: %u passed, %u failed\n", passed, failed);
	return failed ? 1 : 0;
}
