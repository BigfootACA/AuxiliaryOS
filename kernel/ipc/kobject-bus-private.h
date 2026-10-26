/* SPDX-License-Identifier: LGPL-3.0-or-later */
#ifndef KERNEL_IPC_KOBJECT_BUS_PRIVATE_H
#define KERNEL_IPC_KOBJECT_BUS_PRIVATE_H
#include<kernel/ipc/kobject-bus.h>

/* Per-object fault injection: 1 encoding, 2 delivery, 0 normal operation. */
extern void kobject_bus_test_fail_changed(kobject_bus*bus,unsigned stage);
extern void kobject_bus_flush_changed(kobject_bus*bus);
extern void kobject_bus_test_fail_set(kobject_bus*bus,unsigned id,bool fail);
#endif
