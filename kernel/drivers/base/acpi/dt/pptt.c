/* SPDX-License-Identifier: LGPL-3.0-or-later */
/* PPTT revision 3: one package, its clusters, their cores and caches. */

#include"acpi-dt.h"
#include<stdio.h>
#include<stdlib.h>

#define PPTT_TYPE_PROCESSOR 0
#define PPTT_TYPE_CACHE 1
#define PPTT_FLAG_PHYSICAL_PACKAGE (1U<<0)
#define PPTT_FLAG_PROCESSOR_ID_VALID (1U<<1)
#define PPTT_FLAG_IS_LEAF (1U<<3)
#define PPTT_FLAG_IDENTICAL (1U<<4)
#define PPTT_CACHE_SIZE_VALID (1U<<0)
#define PPTT_CACHE_SETS_VALID (1U<<1)
#define PPTT_CACHE_ASSOC_VALID (1U<<2)
#define PPTT_CACHE_ALLOC_VALID (1U<<3)
#define PPTT_CACHE_TYPE_VALID (1U<<4)
#define PPTT_CACHE_POLICY_VALID (1U<<5)
#define PPTT_CACHE_LINE_VALID (1U<<6)
#define PPTT_CACHE_ID_VALID (1U<<7)
#define PPTT_CACHE_READ_WRITE 0x2
#define PPTT_CACHE_DATA 0x0
#define PPTT_CACHE_INSTRUCTION 0x1
#define PPTT_CACHE_UNIFIED 0x2
#define PPTT_NO_NODE (-1)
#define PPTT_HEADER 36U

typedef struct __attribute__((packed)) pptt_processor{
	uint8_t type;
	uint8_t length;
	uint16_t reserved;
	uint32_t flags;
	uint32_t parent;
	uint32_t uid;
	uint32_t resources;
}pptt_processor;

typedef struct __attribute__((packed)) pptt_cache{
	uint8_t type;
	uint8_t length;
	uint16_t reserved;
	uint32_t flags;
	uint32_t next;
	uint32_t size;
	uint32_t sets;
	uint8_t associativity;
	uint8_t attributes;
	uint16_t line;
	uint32_t id;
}pptt_cache;

typedef struct pptt_cluster{
	int l2;
	bool shared;
	uint32_t l2_offset;
}pptt_cluster;

static int next_level(const void*fdt,int node){
	uint64_t phandle;
	if(node<0||acpi_dt_get_integer(fdt,node,"next-level-cache",&phandle))return PPTT_NO_NODE;
	return acpi_dt_node_by_phandle(fdt,(uint32_t)phandle);
}

static uint64_t cache_property(const void*fdt,int node,const char*prefix,const char*name){
	char property[40];
	uint64_t value;
	snprintf(property,sizeof(property),"%scache-%s",prefix,name);
	return acpi_dt_get_integer(fdt,node,property,&value)?0:value;
}

static bool has_cache(const void*fdt,int node,const char*prefix){
	return node>=0&&cache_property(fdt,node,prefix,"size");
}

static void write_processor(uint8_t*at,uint32_t flags,uint32_t parent,uint32_t uid,const uint32_t*resources,uint32_t count){
	pptt_processor*node=(pptt_processor*)at;
	node->type=PPTT_TYPE_PROCESSOR;
	node->length=(uint8_t)(sizeof(*node)+count*sizeof(uint32_t));
	node->flags=flags;
	node->parent=parent;
	node->uid=uid;
	node->resources=count;
	if(count)memcpy(node+1,resources,count*sizeof(uint32_t));
}

static void write_cache(uint8_t*at,const void*fdt,int node,const char*prefix,uint8_t kind,uint32_t next,uint32_t id){
	pptt_cache*cache=(pptt_cache*)at;
	uint64_t size=cache_property(fdt,node,prefix,"size");
	uint64_t sets=cache_property(fdt,node,prefix,"sets");
	uint64_t line=cache_property(fdt,node,prefix,"line-size");
	cache->type=PPTT_TYPE_CACHE;
	cache->length=(uint8_t)sizeof(*cache);
	cache->flags=PPTT_CACHE_ALLOC_VALID|PPTT_CACHE_TYPE_VALID|PPTT_CACHE_POLICY_VALID|PPTT_CACHE_ID_VALID;
	cache->next=next;
	cache->attributes=(uint8_t)(PPTT_CACHE_READ_WRITE|(kind<<2));
	cache->id=id;
	if(size&&size<=UINT32_MAX){
		cache->size=(uint32_t)size;
		cache->flags|=PPTT_CACHE_SIZE_VALID;
	}
	if(sets&&sets<=UINT32_MAX){
		cache->sets=(uint32_t)sets;
		cache->flags|=PPTT_CACHE_SETS_VALID;
	}
	if(line&&line<=UINT16_MAX){
		cache->line=(uint16_t)line;
		cache->flags|=PPTT_CACHE_LINE_VALID;
	}
	if(size&&sets&&line&&!(size%(sets*line))&&size/(sets*line)<=UINT8_MAX){
		cache->associativity=(uint8_t)(size/(sets*line));
		cache->flags|=PPTT_CACHE_ASSOC_VALID;
	}
}

int acpi_dt_build_pptt(acpi_dt_context*context,acpi_dt_table*table){
	pptt_cluster clusters[ACPI_MAX_CLUSTERS];
	uint32_t cluster_offset[ACPI_MAX_CLUSTERS],resources[2],count,cache_count=0,resource_total=0,id=1,l3_offset=0;
	const void*fdt=context->fdt;
	const acpi_dt_topology*topology=&context->topology;
	if(!topology->core_count||!topology->cluster_count)return ENODEV;
	for(size_t c=0;c<topology->cluster_count;c++){
		clusters[c].l2=PPTT_NO_NODE;
		clusters[c].shared=true;
	}
	/* A cluster's L2 is shared only when every core names the same one. */
	for(size_t i=0;i<topology->core_count;i++){
		pptt_cluster*entry=clusters+topology->cores[i].cluster;
		int next=next_level(fdt,topology->cores[i].node);
		if(!has_cache(fdt,next,""))next=PPTT_NO_NODE;
		if(entry->l2==PPTT_NO_NODE)entry->l2=next;
		else if(entry->l2!=next)entry->shared=false;
	}
	int l3=next_level(fdt,clusters[0].l2);
	if(!has_cache(fdt,l3,""))l3=PPTT_NO_NODE;
	for(size_t c=0;c<topology->cluster_count;c++)
		if(!clusters[c].shared||next_level(fdt,clusters[c].l2)!=l3)l3=PPTT_NO_NODE;
	size_t length=PPTT_HEADER+sizeof(pptt_processor)*(1+topology->cluster_count+topology->core_count);
	if(l3!=PPTT_NO_NODE)cache_count++;
	for(size_t c=0;c<topology->cluster_count;c++)if(clusters[c].shared&&clusters[c].l2!=PPTT_NO_NODE)cache_count++;
	for(size_t i=0;i<topology->core_count;i++){
		int core=topology->cores[i].node;
		if(has_cache(fdt,core,"i-"))resource_total++;
		if(has_cache(fdt,core,"d-"))resource_total++;
		if(!clusters[topology->cores[i].cluster].shared&&has_cache(fdt,next_level(fdt,core),""))cache_count++;
	}
	cache_count+=resource_total;
	if(l3!=PPTT_NO_NODE)resource_total++;
	for(size_t c=0;c<topology->cluster_count;c++)if(clusters[c].shared&&clusters[c].l2!=PPTT_NO_NODE)resource_total++;
	length+=cache_count*sizeof(pptt_cache)+resource_total*sizeof(uint32_t);
	uint8_t*bytes=calloc(1,length);
	if(!bytes)return ENOMEM;
	/* Caches go last: shared ones first, then each core's own. */
	uint32_t cache_offset=(uint32_t)(length-cache_count*sizeof(pptt_cache));
	if(l3!=PPTT_NO_NODE){
		l3_offset=cache_offset;
		write_cache(bytes+cache_offset,fdt,l3,"",PPTT_CACHE_UNIFIED,0,id++);
		cache_offset+=(uint32_t)sizeof(pptt_cache);
	}
	for(size_t c=0;c<topology->cluster_count;c++){
		clusters[c].l2_offset=0;
		if(!clusters[c].shared||clusters[c].l2==PPTT_NO_NODE)continue;
		clusters[c].l2_offset=cache_offset;
		write_cache(bytes+cache_offset,fdt,clusters[c].l2,"",PPTT_CACHE_UNIFIED,0,id++);
		cache_offset+=(uint32_t)sizeof(pptt_cache);
	}
	uint32_t offset=PPTT_HEADER,package=offset;
	count=0;
	if(l3_offset)resources[count++]=l3_offset;
	write_processor(bytes+offset,PPTT_FLAG_PHYSICAL_PACKAGE,0,0,resources,count);
	offset+=(uint32_t)(sizeof(pptt_processor)+count*sizeof(uint32_t));
	for(size_t c=0;c<topology->cluster_count;c++){
		cluster_offset[c]=offset;
		count=0;
		if(clusters[c].l2_offset)resources[count++]=clusters[c].l2_offset;
		write_processor(bytes+offset,PPTT_FLAG_IDENTICAL,package,0,resources,count);
		offset+=(uint32_t)(sizeof(pptt_processor)+count*sizeof(uint32_t));
	}
	for(size_t i=0;i<topology->core_count;i++){
		int core=topology->cores[i].node;
		size_t c=topology->cores[i].cluster;
		uint32_t core_cache=0;
		count=0;
		if(!clusters[c].shared&&has_cache(fdt,next_level(fdt,core),"")){
			core_cache=cache_offset;
			write_cache(bytes+cache_offset,fdt,next_level(fdt,core),"",PPTT_CACHE_UNIFIED,0,id++);
			cache_offset+=(uint32_t)sizeof(pptt_cache);
		}
		if(has_cache(fdt,core,"i-")){
			write_cache(bytes+cache_offset,fdt,core,"i-",PPTT_CACHE_INSTRUCTION,core_cache,id++);
			resources[count++]=cache_offset;
			cache_offset+=(uint32_t)sizeof(pptt_cache);
		}
		if(has_cache(fdt,core,"d-")){
			write_cache(bytes+cache_offset,fdt,core,"d-",PPTT_CACHE_DATA,core_cache,id++);
			resources[count++]=cache_offset;
			cache_offset+=(uint32_t)sizeof(pptt_cache);
		}
		write_processor(
			bytes+offset,PPTT_FLAG_PROCESSOR_ID_VALID|PPTT_FLAG_IS_LEAF,cluster_offset[c],
			topology->cores[i].uid,resources,count
		);
		offset+=(uint32_t)(sizeof(pptt_processor)+count*sizeof(uint32_t));
	}
	memmove(bytes,bytes+PPTT_HEADER,length-PPTT_HEADER);
	memcpy(table->signature,"PPTT",4);
	table->revision=3;
	table->data=bytes;
	table->size=length-PPTT_HEADER;
	return 0;
}
