/* SPDX-License-Identifier: LGPL-3.0-or-later */

#ifndef KERNEL_MM_NUMA_TABLES_PRIVATE_H
#define KERNEL_MM_NUMA_TABLES_PRIVATE_H

#include<stdint.h>
#include<stddef.h>
#include"../numa-private.h"

typedef struct numa_acpi_cpu_id{
	uint32_t uid;
	uint64_t firmware_id;
}numa_acpi_cpu_id_t;

extern int numa_srat_parse(
	const void*table,size_t size,const numa_acpi_cpu_id_t*ids,size_t nr_ids,
	numa_builder_t*builder
);
extern int numa_slit_parse(const void*table,size_t size,numa_builder_t*builder);

#endif
