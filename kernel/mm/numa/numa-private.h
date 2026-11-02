/* SPDX-License-Identifier: LGPL-3.0-or-later */

#ifndef KERNEL_MM_NUMA_PRIVATE_H
#define KERNEL_MM_NUMA_PRIVATE_H

#include<defines.h>
#include<errno.h>
#include<stdint.h>
#include<stddef.h>
#include<stdbool.h>
#include<kernel/mm/numa.h>
#include"../page_alloc/page-allocator-private.h"

typedef struct numa_builder{
	numa_source_t source;
	bool enabled;
	bool have_memory;
	bool have_cpu;
	bool malformed;
	size_t nr_memory;
	size_t nr_cpu;
	size_t nr_distance;
	struct{
		uint64_t start;
		uint64_t end;
		uint32_t fw_nid;
		numa_range_kind_t kind;
	}*memory;
	struct{
		uint64_t firmware_id;
		uint32_t fw_nid;
		bool enabled;
	}*cpu;
	struct{
		uint32_t from;
		uint32_t to;
		uint8_t distance;
		bool explicit_entry;
	}*distance;
	struct{
		uint16_t segment;
		uint16_t bdf;
		uint32_t fw_nid;
	}*generic;
	size_t nr_generic;
	uint64_t unaffiliated_bytes;
}numa_builder_t;

extern numa_builder_t*numa_builder_begin(numa_source_t source,bool enabled);
extern int numa_builder_memory(
	numa_builder_t*builder,uint32_t fw_nid,uint64_t start,uint64_t end,
	numa_range_kind_t kind
);
extern int numa_builder_cpu(
	numa_builder_t*builder,uint64_t firmware_id,uint32_t fw_nid,bool enabled
);
extern int numa_builder_distance(numa_builder_t*builder,uint32_t from,uint32_t to,uint8_t distance);
extern int numa_builder_generic(
	numa_builder_t*builder,uint16_t segment,uint16_t bdf,uint32_t fw_nid
);
extern int numa_builder_unaffiliated(numa_builder_t*builder,uint64_t bytes);
/* Consumes the builder, clearing *builder whether or not it succeeds. */
extern numa_topology_t*numa_builder_finish(numa_builder_t**builder);
extern void numa_builder_abort(numa_builder_t*builder);
extern numa_topology_t*numa_topology_uma(void);
extern int numa_topology_validate(const numa_topology_t*topology);

#endif
