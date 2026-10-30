/* SPDX-License-Identifier: LGPL-3.0-or-later */

#ifndef KERNEL_FIRMWARE_ACPI_OBJECT_PRIVATE_H
#define KERNEL_FIRMWARE_ACPI_OBJECT_PRIVATE_H

#include"acpi-private.h"

struct file;

extern unsigned acpi_snapshot_table_count(const acpi_snapshot*snapshot);
extern const acpi_node*acpi_snapshot_table_at(const acpi_snapshot*snapshot,unsigned ordinal);
extern unsigned acpi_snapshot_table_instance(const acpi_snapshot*snapshot,const acpi_node*node);
extern const acpi_node*acpi_snapshot_table_find(
	const acpi_snapshot*snapshot,const char signature[4],uint64_t instance
);
extern int acpi_snapshot_table_file(
	const acpi_snapshot*snapshot,const acpi_node*node,size_t*length,struct file**out
);

#endif
