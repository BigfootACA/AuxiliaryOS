/* SPDX-License-Identifier: LGPL-3.0-or-later */
/*
 * What may still write a previous system's memory with no IOMMU in between:
 * the trace buffers of the CPUs, and remote processors it left running.
 */
#ifndef ARM64_PREVIOUS_MASTERS_H
#define ARM64_PREVIOUS_MASTERS_H
#include<stdint.h>
#include<stdbool.h>
#include<libfdt.h>
#include<kernel/core/fdt.h>

typedef enum previous_sysreg{
	PREVIOUS_DEBUG_FEATURES,	/* ID_AA64DFR0_EL1 */
	PREVIOUS_TRACE_ID,		/* TRBIDR_EL1 */
	PREVIOUS_TRACE_LIMIT,		/* TRBLIMITR_EL1 */
	PREVIOUS_PROFILE_ID,		/* PMBIDR_EL1 */
	PREVIOUS_PROFILE_LIMIT,		/* PMBLIMITR_EL1 */
}previous_sysreg;
typedef uint64_t(*previous_sysreg_read)(previous_sysreg reg);

typedef enum previous_remote{
	PREVIOUS_REMOTE_NONE,		/* nothing here drives this node as one */
	PREVIOUS_REMOTE_STOPPED,	/* off, or started again by this system */
	PREVIOUS_REMOTE_RUNNING,	/* the previous system's, or not known */
}previous_remote;
typedef previous_remote(*previous_remote_look)(fdt tree,int node);

/* Whether this CPU's own trace or profiling buffer is on. */
extern bool previous_cpu_traces(previous_sysreg_read read);
/* The same on every running CPU: why one may write memory, or NULL. */
extern const char*previous_cpus_check(previous_sysreg_read read);
/* Every enabled remote processor of the tree: why one may write memory, or NULL. */
extern const char*previous_remotes_check(fdt tree,previous_remote_look look);
/* Both, on this machine. May sleep. */
extern const char*previous_masters_running(void);
#endif
