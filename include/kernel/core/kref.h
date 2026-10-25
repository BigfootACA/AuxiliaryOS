/* SPDX-License-Identifier: GPL-2.0-only */
#ifndef _KERNEL_CORE_KREF_H
#define _KERNEL_CORE_KREF_H
#include<defines.h>
#include<assert.h>
#include<stdbool.h>
#include<limits.h>

struct kref{
	unsigned refcount;
};
#define KREF_INIT(n) {.refcount=(n)}

static inline void kref_init(struct kref*ref){
	__atomic_store_n(&ref->refcount,1,__ATOMIC_RELAXED);
}

static inline unsigned kref_read(const struct kref*ref){
	return __atomic_load_n(&ref->refcount,__ATOMIC_RELAXED);
}

static inline bool kref_get_unless_zero(struct kref*ref){
	unsigned n=kref_read(ref);
	while(n){
		if(n==UINT_MAX)return true;
		if(__atomic_compare_exchange_n(&ref->refcount,&n,n+1,false,
			__ATOMIC_ACQUIRE,__ATOMIC_RELAXED))return true;
	}
	return false;
}

static inline void kref_get(struct kref*ref){
	bool held=kref_get_unless_zero(ref);
	assert(held);
}

static inline int kref_put(struct kref*ref,void(*release)(struct kref*ref)){
	unsigned n=kref_read(ref);
	assert(release);
	for(;;){
		assert(n);
		if(!n||n==UINT_MAX)return 0;
		if(__atomic_compare_exchange_n(&ref->refcount,&n,n-1,false,
			__ATOMIC_ACQ_REL,__ATOMIC_RELAXED))break;
	}
	if(n!=1)return 0;
	release(ref);
	return 1;
}
#endif
