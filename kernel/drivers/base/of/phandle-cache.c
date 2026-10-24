/* SPDX-License-Identifier: LGPL-3.0-or-later */
#include"of-private.h"
#include<kernel/core/sections.h>
#include<kernel/core/spinlock.h>

/* Vendor trees carry over 2000 phandles; a miss scans the whole tree. */
#define OF_PHANDLE_CACHE_SIZE 8192U
#define OF_PHANDLE_CACHE_MASK (OF_PHANDLE_CACHE_SIZE-1U)

typedef struct of_phandle_cache_entry{
	uint32_t phandle;
	int node;
}of_phandle_cache_entry;

static of_phandle_cache_entry phandle_cache[OF_PHANDLE_CACHE_SIZE];
static spinlock phandle_cache_lock=spinlock_initiator;
static fdt phandle_cache_tree;
static bool phandle_cache_ready;
static bool phandle_cache_building;
static bool phandle_cache_overflow;

static unsigned of_phandle_cache_index(uint32_t phandle){
	return (unsigned)(phandle^(phandle>>11)^(phandle>>22))&OF_PHANDLE_CACHE_MASK;
}

static bool of_phandle_cache_insert(uint32_t phandle,int node){
	unsigned index=of_phandle_cache_index(phandle);
	for(unsigned probe=0;probe<OF_PHANDLE_CACHE_SIZE;probe++){
		of_phandle_cache_entry*entry=&phandle_cache[(index+probe)&OF_PHANDLE_CACHE_MASK];
		if(!entry->phandle||entry->phandle==phandle){
			*entry=(of_phandle_cache_entry){.phandle=phandle,.node=node};
			return true;
		}
	}
	return false;
}

static int of_phandle_cache_lookup(uint32_t phandle){
	unsigned index=of_phandle_cache_index(phandle);
	for(unsigned probe=0;probe<OF_PHANDLE_CACHE_SIZE;probe++){
		of_phandle_cache_entry*entry=&phandle_cache[(index+probe)&OF_PHANDLE_CACHE_MASK];
		if(entry->phandle==phandle)return entry->node;
		if(!entry->phandle)return -FDT_ERR_NOTFOUND;
	}
	return -FDT_ERR_NOTFOUND;
}

static void of_phandle_cache_build(fdt tree){
	int depth=0,node=-1;
	memzero(phandle_cache,sizeof(phandle_cache));
	phandle_cache_overflow=false;
	while((node=fdt_next_node(tree,node,&depth))>=0){
		uint32_t phandle=fdt_get_phandle(tree,node);
		if(phandle&&!of_phandle_cache_insert(phandle,node)){
			phandle_cache_overflow=true;
			break;
		}
	}
}

int of_find_node_offset_by_phandle(fdt tree,uint32_t phandle,int*out){
	bool build=false,overflow,ready;
	int node;
	if(unlikely(!tree||!out||phandle==0))return EINVAL;
	if(tree!=fdt_virt_address){
		node=fdt_node_offset_by_phandle(tree,phandle);
		if(node<0)return ENOENT;
		*out=node;
		return 0;
	}
	spinlock_lock(&phandle_cache_lock);
	if(phandle_cache_ready&&phandle_cache_tree==tree)
		node=of_phandle_cache_lookup(phandle);
	else if(phandle_cache_building)node=-FDT_ERR_NOTFOUND;
	else{
		phandle_cache_building=true;
		phandle_cache_ready=false;
		phandle_cache_tree=tree;
		node=-FDT_ERR_NOTFOUND;
		build=true;
	}
	overflow=phandle_cache_overflow;
	ready=phandle_cache_ready;
	spinlock_unlock(&phandle_cache_lock);
	if(build){
		of_phandle_cache_build(tree);
		spinlock_lock(&phandle_cache_lock);
		phandle_cache_ready=true;
		phandle_cache_building=false;
		node=of_phandle_cache_lookup(phandle);
		overflow=phandle_cache_overflow;
		ready=true;
		spinlock_unlock(&phandle_cache_lock);
	}
	if(node<0&&(overflow||!ready))node=fdt_node_offset_by_phandle(tree,phandle);
	if(node<0)return ENOENT;
	*out=node;
	return 0;
}

int of_find_node_by_phandle(of_node*from,uint32_t phandle,of_node*out){
	fdt*holder;
	int node,r;
	if(unlikely(!from||!out||phandle==0))return EINVAL;
	if(unlikely(!(holder=from->fdt)||!*holder))return ENODEV;
	if((r=of_find_node_offset_by_phandle(*holder,phandle,&node))!=0)return r;
	*out=(of_node){.fdt=holder,.node=node};
	return 0;
}
