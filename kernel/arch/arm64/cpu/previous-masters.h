/* SPDX-License-Identifier: LGPL-3.0-or-later */
/*
 * What may still write a previous system's memory with no IOMMU in between:
 * the trace buffers of the CPUs, and remote processors it left running.
 */
#ifndef ARM64_PREVIOUS_MASTERS_H
#define ARM64_PREVIOUS_MASTERS_H
#include<stdint.h>
#include<stdbool.h>
#include<defines.h>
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

/*
 * /chosen auxiliaryos,remotes, from whoever handed the machine over: big-endian
 * u32 version and count, then a phandle, a state and flags for every remote
 * processor, then zeros to the end of the room made for it. A flag is a
 * confirmed fact, whatever the state; version 0 is a list that could not be
 * made. Without a list nothing passes. It answers only for remotes without a
 * driver here: one that gets a driver is asked through that, and refused until
 * the driver stops what the system before started.
 */
#define PREVIOUS_REMOTES_PROP "auxiliaryos,remotes"
#define PREVIOUS_REMOTES_VERSION 1U
#define PREVIOUS_REMOTES_HEADER_CELLS 2U
#define PREVIOUS_REMOTES_ENTRY_CELLS 3U
#define PREVIOUS_REMOTES_MAX 64U
#define PREVIOUS_REMOTE_LISTED_OFFLINE 0U
#define PREVIOUS_REMOTE_LISTED_ATTACHED 1U
#define PREVIOUS_REMOTE_LISTED_RUNNING 2U
#define PREVIOUS_REMOTE_OWN_REGIONS BIT(0)	/* its regions are fixed and no-map */
#define PREVIOUS_REMOTE_NOT_ASSIGNED BIT(1)	/* no memory outside them was assigned to it */
#define PREVIOUS_REMOTE_NOT_SENT BIT(2)		/* nor sent to it over a channel */
#define PREVIOUS_REMOTE_NOT_LENT BIT(3)		/* nor given to it by another driver */
#define PREVIOUS_REMOTE_CONTAINED (PREVIOUS_REMOTE_OWN_REGIONS|PREVIOUS_REMOTE_NOT_ASSIGNED|\
	PREVIOUS_REMOTE_NOT_SENT|PREVIOUS_REMOTE_NOT_LENT)

/* Whether this CPU's own trace or profiling buffer is on. */
extern bool previous_cpu_traces(previous_sysreg_read read);
/* The same on every running CPU: why one may write memory, or NULL. */
extern const char*previous_cpus_check(previous_sysreg_read read);
/* Every enabled remote processor of the tree: why one may write memory, or NULL. */
extern const char*previous_remotes_check(fdt tree,previous_remote_look look);
/* Both, on this machine. Only to be asked after a handover. May sleep. */
extern const char*previous_masters_running(void);
#endif
