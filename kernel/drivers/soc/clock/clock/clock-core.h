/* SPDX-License-Identifier: LGPL-3.0-or-later */
#ifndef KERNEL_DRIVERS_SOC_CLOCK_CLOCK_CLOCK_CORE_H
#define KERNEL_DRIVERS_SOC_CLOCK_CLOCK_CLOCK_CORE_H

#include <defines.h>
#include <assert.h>
#include <stdbool.h>
#include <stdint.h>
#include <stddef.h>
#include <limits.h>
#include <stdlib.h>
#include <string.h>
#include <errno.h>
#include <libfdt.h>
#include <kernel/core/fdt.h>
#include <kernel/core/of.h>
#include <kernel/core/log.h>
#include <kernel/core/spinlock.h>
#include <kernel/core/driver.h>
#include <kernel/soc/clock.h>

typedef struct clk_parent_assignment{
	clk*clock;
	clk*parent;
	unsigned index;
}clk_parent_assignment;

typedef struct clk_rate_assignment{
	clk*clock;
	uint64_t rate;
	unsigned index;
}clk_rate_assignment;

extern clk_hw*hw_parent(clk_hw*hw);
extern spinlock clock_lock;
extern bool clk_consumer_owns_hw(device *consumer, clk_hw *hw);
extern int clk_boot_handoff_ready(clk_hw *hw);
extern int clk_set_defaults_node(device*dev,of_node*node,bool clk_supplier);
extern void clk_release_parent_assignments(clk_parent_assignment*assignments,size_t count);
extern void clk_release_rate_assignments(clk_rate_assignment*assignments,size_t count);
extern int clk_collect_parent_assignments(device*dev,of_node*node,bool clk_supplier,clk_parent_assignment**out,size_t*out_count,bool*skip);
extern int clk_collect_rate_assignments(device*dev,of_node*node,bool clk_supplier,clk_rate_assignment**out,size_t*out_count,bool*skip);
extern int clk_sysfs_add(clk_hw*hw);
extern int clk_sysfs_withdraw(clk_hw*hw);
extern int clk_sysfs_restore(clk_hw*hw);
extern void clk_sysfs_discard(clk_hw*hw);

#endif
