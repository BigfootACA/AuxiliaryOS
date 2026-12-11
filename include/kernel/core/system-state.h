/* SPDX-License-Identifier: LGPL-3.0-or-later */
#ifndef _KERNEL_CORE_SYSTEM_STATE_H
#define _KERNEL_CORE_SYSTEM_STATE_H
#include<stdbool.h>
#include<stddef.h>
#include<stdint.h>
#include<kernel/core/identity.h>
#include<kernel/core/irq.h>

#define SYSTEM_STRING_MAX 64
#define SYSTEM_FS_NAME_MAX 256

typedef struct system_memory{
	uint64_t sample_ns,total_bytes,free_bytes;
	bool have_available,have_buffers,have_cached,have_slab;
	uint64_t available_bytes,buffers_bytes,cached_bytes,slab_bytes;
	bool have_swap;
	uint64_t swap_total_bytes,swap_free_bytes;
}system_memory;

typedef struct system_uptime{
	uint64_t sample_ns,uptime_ns;
	bool have_idle_cpu;
	uint64_t idle_cpu_ns;
}system_uptime;

typedef struct system_load{
	uint64_t sample_ns,runnable,tasks;
	bool have_load1,have_load5,have_load15;
	int64_t load1,load5,load15;
}system_load;

typedef struct system_cpu{
	uint32_t cpu;
	bool online,present,possible;
	bool have_package,have_core;
	uint64_t package,core;
	uint64_t midr;
	uint64_t bogomips_x100;
	char model[SYSTEM_STRING_MAX];
	const char*const*features;
	size_t nfeatures;
}system_cpu;

typedef struct system_accounting{
	uint32_t cpu;
	uint64_t sample_ns;
	bool have_user,have_system,have_idle,have_irq,have_switches;
	uint64_t user_ns,system_ns,idle_ns,irq_ns,context_switches;
}system_accounting;

typedef struct system_filesystem{
	char name[SYSTEM_FS_NAME_MAX];
	bool nodev;
}system_filesystem;

typedef struct system_interrupt{
	uint32_t irq;
	uint64_t hwirq,count;
	bool enabled;
	irq_type type;
	char controller[SYSTEM_STRING_MAX];
	char name[SYSTEM_STRING_MAX];
	uint64_t cpu_count[IRQ_STAT_CPU_COUNT];
}system_interrupt;

typedef struct system_snapshot_info{
	uint64_t sample_ns,generation;
	size_t count,bytes;
}system_snapshot_info;

extern uint64_t system_sample_ns(void);
extern uint64_t system_generation(void);
/* A mutable part of the uname identity, the host name, changed. */
extern void system_note_identity_change(void);
extern void system_identity_get(kernel_identity*out);
extern void system_memory_snapshot(system_memory*out);
extern void system_memory_get(system_memory*out);
typedef void(*system_memory_test_hook)(system_memory*out,void*data);
extern void system_memory_set_test_hook(system_memory_test_hook hook,void*data);
extern void system_uptime_get(system_uptime*out);
extern void system_load_get(system_load*out);
extern int system_cpu_topology_get(system_cpu**rows,system_snapshot_info*info);
extern int system_cpu_accounting_get(system_accounting**rows,system_snapshot_info*info);
extern int system_filesystems_get(system_filesystem**rows,system_snapshot_info*info);
extern int system_interrupts_get(system_interrupt**rows,system_snapshot_info*info);
extern size_t system_cpu_ticks(uint64_t*ticks,size_t cap);
#endif
