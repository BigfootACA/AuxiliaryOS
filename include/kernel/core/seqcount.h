/* SPDX-License-Identifier: LGPL-3.0-or-later */
#ifndef _KERNEL_CORE_SEQCOUNT_H
#define _KERNEL_CORE_SEQCOUNT_H

#include<stdbool.h>
#include<defines.h>
#include<stdint.h>
#include<platform.h>

typedef struct seqcount{
	unsigned sequence;
}seqcount_t;

#define seqcount_initiator ((seqcount_t){0})

static inline void seqcount_init(seqcount_t*s){
	__atomic_store_n(&s->sequence,0,__ATOMIC_RELAXED);
}

/* Writers must serialize and disable preemption, e.g. hold a spinlock. */
static inline void write_seqcount_begin(seqcount_t*s){
	__atomic_add_fetch(&s->sequence,1,__ATOMIC_RELAXED);
	__atomic_thread_fence(__ATOMIC_RELEASE);
}

static inline void write_seqcount_end(seqcount_t*s){
	__atomic_add_fetch(&s->sequence,1,__ATOMIC_RELEASE);
}

static inline unsigned read_seqcount_begin(const seqcount_t*s){
	unsigned value;
	do{
		value=__atomic_load_n(&s->sequence,__ATOMIC_ACQUIRE);
		if(value&1)cpu_relax();
	}while(value&1);
	return value;
}

static inline bool read_seqcount_retry(const seqcount_t*s,unsigned start){
	__atomic_thread_fence(__ATOMIC_ACQUIRE);
	return __atomic_load_n(&s->sequence,__ATOMIC_RELAXED)!=start;
}

#endif
