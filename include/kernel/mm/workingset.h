/* SPDX-License-Identifier: LGPL-3.0-or-later */
#ifndef _KERNEL_MM_WORKINGSET_H
#define _KERNEL_MM_WORKINGSET_H
#include<stdint.h>
#include<stddef.h>
#include<stdbool.h>
#include<kernel/core/spinlock.h>
#ifdef __cplusplus
extern "C"{
#endif

typedef struct workingset_slot workingset_slot;
typedef struct workingset workingset;

typedef struct workingset_stats{
	uint64_t refault_file;
	uint64_t activate_file;
	uint64_t shadow_records_file;
	size_t shadow_slots_used;
	size_t shadow_slots_capacity;
	uint64_t shadow_conflict_drops;
}workingset_stats;

struct workingset{
	workingset_slot*slots;
	spinlock*stripes;
	uint64_t*ages;
	size_t set_count;
	size_t stripe_count;
	size_t node_count;
	uint64_t sequence;
	uint64_t generation;
	bool discard_complete;
	spinlock sequence_lock;
	spinlock age_lock;
	spinlock generation_lock;
	spinlock stats_lock;
	workingset_stats stats;
};

/* Allocate a bounded, four-way shadow table for node_count NUMA nodes. */
extern int workingset_init(workingset*ws,size_t capacity,size_t node_count);
/* The caller must quiesce evict/refault users before destroying the table. */
extern void workingset_destroy(workingset*ws);

/*
 * Generation zero initializes a mapping. For truncate or invalidate, the
 * owner must finish discard while holding its exclusive lock, call
 * workingset_discard_complete(), then rotate before releasing that lock.
 * Rotation before discard completion returns zero. Destroy/reinitialize starts
 * a fresh mapping and follows the same ordering before publishing its cookie.
 */
extern uint64_t workingset_generation_next(workingset*ws);
extern int workingset_discard_complete(workingset*ws,uint64_t generation);

/* Advance a node's nonresident age with saturation. */
extern uint64_t workingset_age_advance(workingset*ws,unsigned nid,uint64_t amount);
extern uint64_t workingset_age_read(workingset*ws,unsigned nid);

/*
 * Successful eviction advances age; the shadow stores the age before that
 * increment. This order-0 helper supports file pages only when swap is absent.
 * Memcg reclaim must first define eviction ownership and independent aging for
 * each memcg; this API has no memcg identity and must not be used for it.
 */
extern int workingset_evict(workingset*ws,uint64_t generation,uint64_t index,
	unsigned nid,bool eligible,bool*recorded,uint64_t*eviction_age);

/* Consume one matching shadow on the first successful demand refault. */
extern int workingset_refault(workingset*ws,uint64_t generation,uint64_t index,
	unsigned nid,uint64_t age,size_t active_file_pages,bool*hit,bool*activate);

extern int workingset_stats_read(workingset*ws,workingset_stats*stats);

#ifdef __cplusplus
}
#endif
#endif
