#include<defines.h>
typedef unsigned long size_t;
#include<kernel/mm/cache.h>
void arch_cache_flush(void*start,size_t len){(void)start;(void)len;}
void cache_inv_data(void*addr,size_t len){(void)addr;(void)len;}
void cache_wb_inv_data(void*addr,size_t len){(void)addr;(void)len;}
void cache_wb_data(void*addr,size_t len){(void)addr;(void)len;}
void cache_inv_ins(void*addr,size_t len){(void)addr;(void)len;}
