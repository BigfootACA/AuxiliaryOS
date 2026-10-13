/* SPDX-License-Identifier: LGPL-3.0-or-later */
#ifndef _KERNEL_GENALLOC_H
#define _KERNEL_GENALLOC_H
#include<defines.h>
#include<stdint.h>
#include<stddef.h>
#include<limits.h>
#include<stdbool.h>

#ifdef __cplusplus
extern "C"{
#endif

typedef struct device device;
typedef union of_node of_node;
typedef struct gen_pool gen_pool;

extern gen_pool*gen_pool_create(int min_alloc_order,int nid);
extern int gen_pool_destroy(gen_pool*pool);

extern int gen_pool_add_virt(
	gen_pool*pool,uintptr_t virt,uint64_t phys,size_t size,int nid
);
static inline int gen_pool_add(
	gen_pool*pool,uintptr_t address,size_t size,int nid
){
	return gen_pool_add_virt(pool,address,UINT64_MAX,size,nid);
}

extern uintptr_t gen_pool_alloc(gen_pool*pool,size_t size);
extern uintptr_t gen_pool_alloc_align(gen_pool*pool,size_t size,size_t align);
extern int gen_pool_free(gen_pool*pool,uintptr_t address,size_t size);

extern void*gen_pool_dma_alloc(gen_pool*pool,size_t size,uint64_t*dma);
extern void*gen_pool_dma_alloc_align(
	gen_pool*pool,size_t size,uint64_t*dma,size_t align
);
extern void*gen_pool_dma_zalloc(gen_pool*pool,size_t size,uint64_t*dma);
extern void*gen_pool_dma_zalloc_align(
	gen_pool*pool,size_t size,uint64_t*dma,size_t align
);

extern uint64_t gen_pool_virt_to_phys(gen_pool*pool,uintptr_t address);
extern size_t gen_pool_size(gen_pool*pool);
extern size_t gen_pool_avail(gen_pool*pool);
extern bool gen_pool_has_addr(gen_pool*pool,uintptr_t address,size_t size);

/* A registered pool is discoverable by its provider device or OF node.
 * Lookups retain a provider reference which must be released with
 * gen_pool_put().  Unregister therefore cannot race a live consumer. */
extern int gen_pool_register(
	gen_pool*pool,device*provider,of_node*node,const char*name
);
extern int gen_pool_unregister(gen_pool*pool);
extern gen_pool*gen_pool_get(device*provider,const char*name);
extern gen_pool*of_gen_pool_get(of_node*consumer,const char*property,int index);
extern void gen_pool_put(gen_pool*pool);

#ifdef __cplusplus
}
#endif
#endif
