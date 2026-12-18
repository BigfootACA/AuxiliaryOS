/* SPDX-License-Identifier: LGPL-3.0-or-later */

#ifndef KERNEL_DRIVERS_BASE_PM_PRIVATE_H
#define KERNEL_DRIVERS_BASE_PM_PRIVATE_H

#include<stdbool.h>
#include<stddef.h>
#include<stdint.h>
#include<kernel/core/driver.h>
#include<kernel/task/sync.h>

/* Every registered device on one node, at most capacity of them. */
extern size_t device_find_all_by_of_node(of_node*node,device**out,size_t capacity);
/* Under the links lock: a suspended device blocks new consumers and children
 * and refuses its own removal until it resumes. */
extern void device_links_pm_suspend(device*dev);
extern void device_links_pm_resume(device*dev);
extern bool device_links_pm_suspended(device*dev);
/* Whether a cell an MFD parent created is suspended. */
extern bool mfd_cells_suspended(device*parent);
#if defined(CONFIG_SELFTEST)&&CONFIG_SELFTEST
/* Too-deep MFD warnings printed so far. */
extern unsigned mfd_test_depth_warnings(void);
#endif

#if defined(CONFIG_SELFTEST)&&CONFIG_SELFTEST
/* Zero restores the default capture bound or stuck-callback warning. */
extern void device_pm_test_timing(uint64_t capture_ms,uint64_t watch_ms);
extern unsigned device_pm_test_watch_fired(void);
extern void device_pm_test_hooks(void(*observed)(void),void(*unpinned)(device*dev));
/* Holds a deferred probe pass on dev between its suspended check and the
 * domain attach, with the pass's lifecycle mutation held. */
extern void device_test_attach_hold(device*dev,completion*entered,completion*release);
/* Deferred-probe passes run so far. */
extern unsigned device_test_deferred_passes(void);
#endif

#endif
