/* SPDX-License-Identifier: LGPL-3.0-or-later */

#ifndef KERNEL_FIRMWARE_FDT_OBJECT_PRIVATE_H
#define KERNEL_FIRMWARE_FDT_OBJECT_PRIVATE_H

#include<defines.h>
#include<kernel/firmware/table.h>

struct file;

/* A sealed, read-only copy of a validated retained FDT. */
extern int firmware_fdt_snapshot_file(const firmware_table*table,size_t*length,struct file**out);

#endif
