/* SPDX-License-Identifier: LGPL-3.0-or-later */

#ifndef KERNEL_DRIVERS_BASE_OBSERVATION_PRIVATE_H
#define KERNEL_DRIVERS_BASE_OBSERVATION_PRIVATE_H

#include<stddef.h>
#include<kernel/core/driver.h>

#include<stdint.h>

extern int device_observation_begin(void);
/* Waits up to timeout_ms for in-flight lifecycle mutations to end; it does
 * not wait while a handoff capture holds the reservation. */
extern int device_observation_begin_timeout(uint64_t timeout_ms);
/* True once for the last end after a lifecycle mutation was refused: the
 * caller kicks a deferred-probe pass. */
extern bool device_observation_end(void);
/* Taken under an observation: a handoff capture fails with EBUSY until the
 * pin is dropped, while lifecycle mutations proceed. */
extern void device_observation_pin(void);
extern void device_observation_unpin(void);

#if defined(CONFIG_SELFTEST)&&CONFIG_SELFTEST
/* Runs inside a capture once the reservation is held; nonzero fails it. */
extern void device_handoff_test_capture_hook(int(*reserved)(void));
#endif
/* The caller holds an observation, so the returned registry pointers are pinned. */
extern device**device_observation_copy(size_t*count);

#endif
