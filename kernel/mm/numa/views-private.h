/* SPDX-License-Identifier: LGPL-3.0-or-later */

#ifndef KERNEL_MM_NUMA_VIEWS_PRIVATE_H
#define KERNEL_MM_NUMA_VIEWS_PRIVATE_H

#include<kernel/fs/sysfs.h>
#include<kernel/mm/numa.h>

typedef struct numa_sysfs_view{
	sysfs_attribute attribute;
	char path[128];
	char target[128];
	unsigned kind;
	int nid;
}numa_sysfs_view;

/* NULL views counts the entries without writing them. */
extern int numa_sysfs_build(
	const numa_topology_t*topology,numa_sysfs_view*views,
	size_t capacity,size_t*count
);

extern int numa_cpumap_format(
	const cpumask_t*mask,unsigned width,char*buffer,size_t size
);

extern int numa_format_distance(int nid,char*buffer,size_t size);
extern int numa_format_numastat(int nid,char*buffer,size_t size);

#endif
