/* SPDX-License-Identifier: LGPL-3.0-or-later */

#ifndef KERNEL_KEXEC_PRIVATE_H
#define KERNEL_KEXEC_PRIVATE_H

#include<kernel/core/kexec.h>
#include<kernel/mm/pinned.h>
#include<kernel/mm/memory.h>
#include<kernel/mm/page.h>
#include<kernel/task/sync.h>
#include<kernel/core/log.h>
#include<kernel/core/kernel.h>
#include<kernel/task/task-api.h>
#include<stdlib.h>
#include<string.h>
#include<errno.h>
#include<limits.h>

#define KEXEC_RESOURCE_INITIAL_CAPACITY 16U
#define KEXEC_SEGMENT_LIMIT 128U

typedef struct kexec_resource{
	mm_pinned_region*memory;
	size_t offset;
	size_t size;
	uint32_t permissions;
}kexec_resource;

typedef struct kexec_staged_segment{
	mm_pinned_region*memory;
	uint64_t target;
	size_t size;
	uint32_t permissions;
}kexec_staged_segment;

struct kexec_plan{
	mutex lock;
	kexec_plan_state state;
	kexec_target target;
	kexec_resource*resources;
	size_t resource_count;
	size_t resource_capacity;
	size_t preserved_bytes;
	kexec_staged_segment segments[KEXEC_SEGMENT_LIMIT];
	size_t segment_count;
	size_t staged_bytes;
	kexec_move moves[KEXEC_SEGMENT_LIMIT];
	size_t move_count;
	const kexec_backend_ops*backend;
	void*context;
	bool active;
	bool operating;
	bool backend_prepared;
	bool moves_available;
	bool reserved_tracked;
	uint64_t reserved_generation;
	bool physical_reservation_tracked;
	uint64_t physical_reservation_generation;
};

extern bool kexec_range_valid(uint64_t start,size_t size);
extern bool kexec_ranges_overlap(uint64_t a,size_t a_size,uint64_t b,size_t b_size);
extern bool kexec_plan_covered(const kexec_plan*plan,uint64_t start,size_t size,uint32_t permissions);
/* Borrow one contiguous retained/staged source; caller serializes plan lifetime
 * and mutation, as for covered(). Does not make a destination readable yet. */
extern const void*kexec_plan_source(const kexec_plan*plan,uint64_t start,size_t size,uint32_t permissions);
extern int kexec_target_validate(const kexec_plan*plan);
extern int kexec_moves_build(kexec_plan*plan);
extern mm_pinned_region*kexec_alloc_outside_targets(const kexec_plan*plan,unsigned order);
extern void kexec_plan_discard_resources(kexec_plan*plan);
extern int kexec_plan_claim(kexec_plan*plan);
extern void kexec_plan_unclaim(kexec_plan*plan);

#endif
