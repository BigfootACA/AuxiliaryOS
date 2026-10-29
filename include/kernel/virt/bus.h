/* SPDX-License-Identifier: LGPL-3.0-or-later */

#ifndef KERNEL_VIRT_BUS_H
#define KERNEL_VIRT_BUS_H

#include<stdint.h>
#include<stddef.h>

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
/* Wait until every scheduled VM cleanup has run. */
extern void virt_bus_test_flush(void);

#endif
