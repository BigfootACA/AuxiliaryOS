/* SPDX-License-Identifier: LGPL-3.0-or-later */

#ifndef KERNEL_MM_NUMA_H
#define KERNEL_MM_NUMA_H

#include<stdint.h>
#include<stddef.h>
#include<stdbool.h>
#include<kernel/mm/nodemask.h>
#include<kernel/task/cpumask.h>

#define NUMA_NO_NODE (-1)
#define NUMA_NO_PXM UINT32_MAX
#define NUMA_DIST_LOCAL 10U
#define NUMA_DIST_REMOTE 20U
#define NUMA_DIST_UNREACHABLE 255U
#define NUMA_GENERATION_INITIAL 1U
#define NUMA_MAX_AFFINITY_RANGES 4096U
#define NUMA_MAX_CPU_AFFINITIES 256U
#define NUMA_MAX_GENERIC_INITIATORS 256U

typedef enum numa_source{
	NUMA_SOURCE_UMA,
	NUMA_SOURCE_OF,
	NUMA_SOURCE_ACPI,
}numa_source_t;

typedef enum numa_range_kind{
	NUMA_RANGE_USABLE,
	NUMA_RANGE_RESERVED,
	NUMA_RANGE_AFFINITY,
	NUMA_RANGE_HOTPLUG,
	NUMA_RANGE_NONVOLATILE,
}numa_range_kind_t;

typedef struct numa_range{
	uint64_t start;
	uint64_t end;
	int nid;
	uint32_t flags;
	numa_range_kind_t kind;
}numa_range_t;

typedef struct numa_cpu_affinity{
	uint64_t firmware_id;
	int nid;
	bool enabled;
}numa_cpu_affinity_t;

typedef struct numa_generic_initiator{
	uint16_t segment;
	uint16_t bdf;
	int nid;
}numa_generic_initiator_t;

typedef struct numa_stats{
	uint64_t alloc_hit;
	uint64_t alloc_miss;
	uint64_t alloc_foreign;
	uint64_t interleave_hit;
	uint64_t local_node;
	uint64_t other_node;
	uint64_t migrate_attempted;
	uint64_t migrate_succeeded;
	uint64_t migrate_failed;
}numa_stats_t;

typedef struct numa_node{
	int nid;
	uint32_t pxm;
	bool possible;
	bool online;
	bool has_cpu;
	bool has_memory;
	/* Discovered CPUs, including CPUs that did not come online. */
	cpumask_t cpus;
	uint64_t managed_bytes;
	uint64_t reserved_bytes;
	uint64_t unaffiliated_bytes;
	numa_stats_t stats;
}numa_node_t;

typedef struct numa_topology{
	unsigned refs;
	uint64_t generation;
	bool enabled;
	numa_source_t source;
	unsigned nr_nodes;
	int max_nid;
	nodemask_t possible;
	nodemask_t online;
	nodemask_t has_cpu;
	nodemask_t has_memory;
	nodemask_t has_generic_initiator;
	cpumask_t online_cpus;
	numa_node_t*nodes;
	size_t nr_ranges;
	numa_range_t*ranges;
	size_t nr_cpu_affinities;
	numa_cpu_affinity_t*cpu_affinities;
	size_t nr_generic_initiators;
	numa_generic_initiator_t*generic_initiators;
	uint8_t*distance;
}numa_topology_t;

extern numa_topology_t*numa_topology_get(void);
extern numa_topology_t*numa_topology_ref(numa_topology_t*topology);
extern void numa_topology_put(numa_topology_t*topology);
extern uint64_t numa_generation(void);
extern bool numa_enabled(void);
extern int numa_max_node(void);
extern unsigned numa_possible_nodes(void);
extern unsigned numa_online_nodes(void);
extern int numa_node_get(int nid,numa_node_t*out);
extern int numa_node_from_pxm(uint32_t pxm);
extern uint32_t numa_pxm_from_node(int nid);
extern unsigned numa_distance(int from,int to);
extern uint64_t numa_node_free_bytes(int nid);
extern int numa_cpu_node(unsigned cpu);
extern int numa_of_node_nid(const void*tree,int node);
extern int numa_pci_nid(uint16_t segment,uint16_t bdf);
extern int numa_node_for_phys(uint64_t physical);
extern int numa_node_for_range(uint64_t start,uint64_t end);
extern int numa_nearest_memory_node(int from,const nodemask_t*allowed);
extern void numa_memory_mask(nodemask_t*mask);
extern void numa_cpu_mask(cpumask_t*mask);
extern void numa_node_cpu_mask(int nid,cpumask_t*mask);
extern int numa_bind_cpus(void);
extern int numa_replace_topology(numa_topology_t*topology);
extern void numa_early_init(void);
extern bool numa_disabled(void);

#endif
