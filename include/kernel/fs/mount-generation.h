/* SPDX-License-Identifier: LGPL-3.0-or-later */

#ifndef KERNEL_FS_MOUNT_GENERATION_H
#define KERNEL_FS_MOUNT_GENERATION_H

#include<stdint.h>
#include<kernel/core/initdata.h>

/* Changes only when a mount becomes visible or is successfully detached. */
extern uint64_t filesystem_mount_generation(void);
/* Publish a namespace creation or teardown to the same observers. */
extern void filesystem_mount_notify_change(void);

/* Observers run after successful publication/detachment, outside VFS locks. */
typedef void(*filesystem_mount_observer)(void);
#define REGISTER_MOUNT_OBSERVER(_func) INITDATA(mount_observer_##_func,INITDATA_FS_MOUNT_OBSERVER,_func)

#endif
