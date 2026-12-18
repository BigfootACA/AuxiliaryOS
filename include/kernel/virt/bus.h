/* SPDX-License-Identifier: LGPL-3.0-or-later */

#ifndef KERNEL_VIRT_BUS_H
#define KERNEL_VIRT_BUS_H

#include<stdint.h>
#include<stddef.h>
#include<stdbool.h>

#define VIRT_BUS_ROOT "/kernel/virt"
#define VIRT_BUS_VMS VIRT_BUS_ROOT "/vms"

typedef enum virt_bus_state{
	VIRT_BUS_CONFIGURED,
	VIRT_BUS_READY,
	VIRT_BUS_STARTING,
	VIRT_BUS_RUNNING,
	VIRT_BUS_STOPPING,
	VIRT_BUS_STOPPED,
	VIRT_BUS_FAILED,
	VIRT_BUS_QUARANTINED,
	VIRT_BUS_DESTROYED,
}virt_bus_state;

extern const char*virt_bus_state_name(virt_bus_state state);

/* Where a self test makes Create stop, to check every rollback. */
typedef enum virt_bus_test_failure{
	VIRT_BUS_TEST_FAIL_NONE,
	VIRT_BUS_TEST_FAIL_OBJECTS,
	VIRT_BUS_TEST_FAIL_WATCH,
	VIRT_BUS_TEST_FAIL_CAPABILITY,
	VIRT_BUS_TEST_FAIL_PERMISSIONS,
	VIRT_BUS_TEST_FAIL_REPLY,
	VIRT_BUS_TEST_FAIL_COMMIT,
	VIRT_BUS_TEST_FAIL_PLATFORM,
	VIRT_BUS_TEST_FAIL_DEVICE_PROPERTIES,
	VIRT_BUS_TEST_FAIL_DEVICE_REPLY,
}virt_bus_test_failure;

/*
 * Self-test support: a capability for the VM published at path, as Create
 * would return it. NULL with errno when no such VM is published. The
 * caller drops it with file_unref().
 */
struct file;
extern struct file*virt_bus_test_capability(const char*path);
/* Make the next Create stop at one step, or proceed with NONE. */
extern void virt_bus_test_fail_create(virt_bus_test_failure failure);
/* How many VMs the bus has published. */
extern unsigned virt_bus_test_vm_count(void);
/* How many capability files are live: a failed Create leaks none. */
extern unsigned virt_bus_test_cap_count(void);
/* Place a CPU's worker just before a sequence wrap, or give it a pending
 * access a completion has to name, so the run page can be driven there. */
extern int virt_bus_test_cpu_last_seq(const char*path,unsigned id,
	uint64_t seq);
extern int virt_bus_test_cpu_pending(const char*path,unsigned id,
	uint64_t epoch,unsigned size);
/* Bounded reply sequence for a client-written run page sequence. */
extern uint64_t virt_bus_cpu_gap_seq(uint64_t last_seq,uint64_t request_seq);
extern uint64_t virt_bus_cpu_answer_seq(uint64_t last_seq,
	uint64_t request_seq);
/* The core object behind a published VM, and one device dispatch as the run
 * path would make it, for tests that have no guest to fault. */
struct virt_vm;
struct virt_mmio_access;
extern struct virt_vm*virt_bus_test_core(const char*path);
extern int virt_bus_test_device_dispatch(const char*path,
	struct virt_mmio_access*access);
extern int virt_bus_test_ioevent_dispatch(const char*path,
	struct virt_mmio_access*access);
/* Wait until every scheduled VM cleanup has run. */
extern void virt_bus_test_flush(void);
/* Event sends from VM methods must happen under the teardown barrier. */
extern void virt_bus_test_reset_event_control(void);
extern unsigned virt_bus_test_events_outside_control(void);
/* Pause the managed core DeviceAdd admission for a teardown race test. */
extern void virt_bus_test_device_add_gate_enable(void);
extern void virt_bus_test_device_add_gate_disable(void);
extern int virt_bus_test_device_add_gate_wait(void);
/* Exercise Create's platform-copy failure with a caller address space. */
struct mm_struct;
extern int virt_bus_test_alloc_with_mm(struct mm_struct*mm);
/* Enable the deterministic full-selftest provider before namespace prepare. */
extern void virt_bus_test_enable_fake_engine(void);
extern void virt_bus_test_disable_fake_engine(void);
extern bool virt_bus_test_fake_engine_enabled(void);
extern void virt_bus_test_fake_engine_drop_during_create(void);
typedef struct virt_bus_test_scope{
	bool fake_enabled;
	bool namespace_prepared;
	const void* engine;
}virt_bus_test_scope;
extern void virt_bus_test_scope_begin(virt_bus_test_scope*scope);
extern int virt_bus_test_scope_end(virt_bus_test_scope*scope);
extern const char*virt_bus_test_provider_name(void);

#endif
