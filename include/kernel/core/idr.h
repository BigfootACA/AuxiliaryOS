/* SPDX-License-Identifier: GPL-2.0-only */
#ifndef _KERNEL_CORE_IDR_H
#define _KERNEL_CORE_IDR_H
#include<stdbool.h>
#include<limits.h>
#include<kernel/core/gfp.h>
#include<kernel/core/spinlock.h>

struct idr_entry;
struct idr{
	spinlock lock;
	struct idr_entry*head;
	unsigned idr_next;
};
struct ida{
	struct idr idr;
};
#define IDR_INIT(name) {.lock=spinlock_initiator}
#define DEFINE_IDR(name) struct idr name=IDR_INIT(name)
#define IDA_INIT(name) {.idr=IDR_INIT(name)}
#define DEFINE_IDA(name) struct ida name=IDA_INIT(name)

extern void idr_init(struct idr*idr);
extern int idr_alloc(struct idr*idr,void*ptr,int start,int end,gfp_t flags);
extern int idr_alloc_cyclic(struct idr*idr,void*ptr,int start,int end,gfp_t flags);
extern void*idr_find(struct idr*idr,unsigned long id);
extern void*idr_remove(struct idr*idr,unsigned long id);
extern void*idr_replace(struct idr*idr,void*ptr,unsigned long id);
extern void*idr_get_next(struct idr*idr,int*id);
extern int idr_for_each(struct idr*idr,int(*fn)(int id,void*ptr,void*data),void*data);
extern bool idr_is_empty(struct idr*idr);
extern void idr_destroy(struct idr*idr);
extern int ida_alloc_range(struct ida*ida,unsigned min,unsigned max,gfp_t flags);

static inline void ida_init(struct ida*ida){idr_init(&ida->idr);}
static inline void ida_destroy(struct ida*ida){idr_destroy(&ida->idr);}
static inline void ida_free(struct ida*ida,unsigned id){idr_remove(&ida->idr,id);}
static inline int ida_alloc(struct ida*ida,gfp_t flags){
	return ida_alloc_range(ida,0,INT_MAX,flags);
}
static inline int ida_alloc_min(struct ida*ida,unsigned min,gfp_t flags){
	return ida_alloc_range(ida,min,INT_MAX,flags);
}
static inline int ida_alloc_max(struct ida*ida,unsigned max,gfp_t flags){
	return ida_alloc_range(ida,0,max,flags);
}
#endif
