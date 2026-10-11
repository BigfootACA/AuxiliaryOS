/* SPDX-License-Identifier: LGPL-3.0-or-later */

#ifndef KERNEL_DRIVERS_BASE_OBSERVATION_PRIVATE_H
#define KERNEL_DRIVERS_BASE_OBSERVATION_PRIVATE_H

#include<stddef.h>
#include<kernel/core/driver.h>

extern int device_observation_begin(void);
extern void device_observation_end(void);
/* The caller holds an observation, so the returned registry pointers are pinned. */
extern device**device_observation_copy(size_t*count);

#endif
