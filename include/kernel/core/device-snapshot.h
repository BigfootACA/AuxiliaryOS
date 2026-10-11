/* SPDX-License-Identifier: LGPL-3.0-or-later */

#ifndef KERNEL_CORE_DEVICE_SNAPSHOT_H
#define KERNEL_CORE_DEVICE_SNAPSHOT_H

#include<stdint.h>
#include<stddef.h>

struct device;
typedef struct device_snapshot device_snapshot;

/* Pins registered devices, driver data and probe/remove lifecycle. Callbacks
 * may sleep. Runtime configuration still needs its driver's ordinary locks;
 * resources of started devices remain immutable outside lifecycle operations. */
extern device_snapshot*device_snapshot_take(void);
extern size_t device_snapshot_count(const device_snapshot*snapshot);
extern struct device*device_snapshot_at(const device_snapshot*snapshot,size_t index);
extern void device_snapshot_release(device_snapshot*snapshot);

#endif
