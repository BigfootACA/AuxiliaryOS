/* SPDX-License-Identifier: LGPL-3.0-or-later */
#ifndef _KERNEL_DRIVERS_STORAGE_MTD_CORE_MTD_OBJECTS_H
#define _KERNEL_DRIVERS_STORAGE_MTD_CORE_MTD_OBJECTS_H

#include<kernel/storage/mtd.h>

extern void mtd_objects_added(mtd_info*mtd);
extern void mtd_objects_removed(mtd_info*mtd);
extern void mtd_objects_changed(mtd_info*mtd);

#endif
