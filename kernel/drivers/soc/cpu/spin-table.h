/* SPDX-License-Identifier: GPL-2.0-only */

#ifndef _KERNEL_DRIVERS_SOC_CPU_SPIN_TABLE_H
#define _KERNEL_DRIVERS_SOC_CPU_SPIN_TABLE_H

#include<defines.h>

typedef struct spin_table_release_ops{
	void*context;
	void(*write)(void*context,uintn_t entry);
	void(*sync)(void*context);
	void(*wake)(void*context);
}spin_table_release_ops;

extern int spin_table_release(
	const spin_table_release_ops*ops,uintn_t entry
);

#endif
