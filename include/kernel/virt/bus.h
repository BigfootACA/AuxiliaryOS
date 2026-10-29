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

/*
 * Self-test support: a capability for the VM published at path, as Create
 * would return it. NULL with errno when no such VM is published. The
 * caller drops it with file_unref().
 */
struct file;
extern struct file*virt_bus_test_capability(const char*path);
/* Read one published VM's guest RAM as a snapshot into buf, for a kernel
 * caller, which cannot receive the SHM descriptor a MemoryRead answers. */
extern int virt_bus_test_read(const char*path,uint64_t address,size_t size,void*buf);
/* Wait until every scheduled VM cleanup has run. */
extern void virt_bus_test_flush(void);

#endif
