/* SPDX-License-Identifier: LGPL-3.0-or-later */

#ifndef KERNEL_MM_NUMA_SOURCE_PRIVATE_H
#define KERNEL_MM_NUMA_SOURCE_PRIVATE_H

#include<stdint.h>
#include<kernel/core/fdt.h>
#include<kernel/firmware/acpi.h>
#include<kernel/mm/numa.h>
#include"../numa-private.h"

typedef struct numa_source_ops{
	const char*name;
	numa_source_t source;
	int priority;
	int(*discover)(numa_builder_t**out);
}numa_source_ops_t;

extern int numa_of_discover_tree(fdt tree,numa_builder_t**out);
#include<kernel/core/sections.h>
#include<kernel/core/initdata.h>

#define REGISTER_NUMA_SOURCE(_key) \
	static const numa_source_ops_t numa_source_##_key; \
	INITDATA(numa_source_##_key,INITDATA_NUMA_SOURCE,&numa_source_##_key); \
	static const numa_source_ops_t numa_source_##_key=

#endif
