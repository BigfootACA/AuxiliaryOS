/* SPDX-License-Identifier: LGPL-3.0-or-later */

#ifndef _KERNEL_CORE_MFD_H
#define _KERNEL_CORE_MFD_H

#include<defines.h>
#include<kernel/core/driver.h>

typedef struct mfd_cell mfd_cell;

struct mfd_cell{
	const char*driver_id;
	const char*of_compatible;
	const char*of_name;
};

extern int mfd_add_devices(device*parent,const mfd_cell*cells,int count);
extern int mfd_remove_devices(device*parent);
extern int mfd_remove_begin(device*parent);
extern void mfd_remove_end(device*parent);

#endif
