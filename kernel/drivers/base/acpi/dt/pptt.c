/* SPDX-License-Identifier: LGPL-3.0-or-later */
/* PPTT revision 3: one package, its clusters, their cores and caches. */

#include"acpi-dt.h"
#include<stdio.h>
#include<stdlib.h>
#if defined(__aarch64__)&&!defined(ACPI_DT_HOST)
#include<cpu-identity.h>
#endif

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
/* The system level cache, which has no device tree node. */
#define PPTT_SYSTEM_CACHE (-2)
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
	uint64_t mpidr;
	uint32_t l2_offset;
}pptt_cluster;

typedef struct pptt_geometry{
	uint64_t size;
	uint64_t sets;
	uint64_t line;
	uint64_t ways;
}pptt_geometry;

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

#if defined(__aarch64__)&&!defined(ACPI_DT_HOST)
static bool identity_geometry(uint64_t mpidr,unsigned level,uint8_t kind,pptt_geometry*out){
	static const uint8_t kinds[]={
		[PPTT_CACHE_DATA]=ARM_CPU_CACHE_DATA,
		[PPTT_CACHE_INSTRUCTION]=ARM_CPU_CACHE_INSTRUCTION,
		[PPTT_CACHE_UNIFIED]=ARM_CPU_CACHE_UNIFIED,
	};
	arm_cpu_identity identity;
	for(size_t i=0;i<ARM_CPU_IDENTITY_MAX;i++){
		if(!arm_cpu_identity_get(i,&identity)||(identity.mpidr&UINT64_C(0xFF00FFFFFF))!=mpidr)continue;
		for(unsigned c=0;c<identity.cache_count;c++){
			const arm_cpu_cache*cache=&identity.caches[c];
			if(cache->level!=level||cache->kind!=kinds[kind])continue;
			*out=(pptt_geometry){(uint64_t)cache->ways*cache->sets*cache->line,cache->sets,cache->line,cache->ways};
			return true;
		}
	}
	return false;
}
#endif

/* The device tree's cache properties, else what the core read from its own CCSIDR. */
static bool geometry(const acpi_dt_context*context,int node,const char*prefix,uint64_t mpidr,unsigned level,uint8_t kind,pptt_geometry*out){
	*out=(pptt_geometry){0};
	if(node==PPTT_SYSTEM_CACHE){
		unsigned ways=0;
		if(!context->services.system_cache||context->services.system_cache(context->services.context,&out->size,&ways))return false;
		out->ways=ways;
		return out->size!=0;
	}
	if(node<0)return false;
	if((out->size=cache_property(context->fdt,node,prefix,"size"))){
		out->sets=cache_property(context->fdt,node,prefix,"sets");
		out->line=cache_property(context->fdt,node,prefix,"line-size");
		if(out->sets&&out->line&&!(out->size%(out->sets*out->line)))out->ways=out->size/(out->sets*out->line);
		return true;
	}
	#if defined(__aarch64__)&&!defined(ACPI_DT_HOST)
	return identity_geometry(mpidr&UINT64_C(0xFF00FFFFFF),level,kind,out);
	#else
	(void)mpidr,(void)level,(void)kind;
	return false;
	#endif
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

static void write_cache(uint8_t*at,const pptt_geometry*shape,uint8_t kind,uint32_t next,uint32_t id){
	pptt_cache*cache=(pptt_cache*)at;
	cache->type=PPTT_TYPE_CACHE;
	cache->length=(uint8_t)sizeof(*cache);
	cache->flags=PPTT_CACHE_ALLOC_VALID|PPTT_CACHE_TYPE_VALID|PPTT_CACHE_POLICY_VALID|PPTT_CACHE_ID_VALID;
	cache->next=next;
	cache->attributes=(uint8_t)(PPTT_CACHE_READ_WRITE|(kind<<2));
	cache->id=id;
	if(shape->size&&shape->size<=UINT32_MAX){
		cache->size=(uint32_t)shape->size;
		cache->flags|=PPTT_CACHE_SIZE_VALID;
	}
	if(shape->sets&&shape->sets<=UINT32_MAX){
		cache->sets=(uint32_t)shape->sets;
		cache->flags|=PPTT_CACHE_SETS_VALID;
	}
	if(shape->line&&shape->line<=UINT16_MAX){
		cache->line=(uint16_t)shape->line;
		cache->flags|=PPTT_CACHE_LINE_VALID;
	}
	if(shape->ways&&shape->ways<=UINT8_MAX){
		cache->associativity=(uint8_t)shape->ways;
		cache->flags|=PPTT_CACHE_ASSOC_VALID;
	}
}

int acpi_dt_build_pptt(acpi_dt_context*context,acpi_dt_table*table){
	pptt_cluster clusters[ACPI_MAX_CLUSTERS];
	uint32_t cluster_offset[ACPI_MAX_CLUSTERS],resources[2],count,cache_count=0,resource_total=0,id=1,l3_offset=0;
	const void*fdt=context->fdt;
	const acpi_dt_topology*topology=&context->topology;
	pptt_geometry shape;
	if(!topology->core_count||!topology->cluster_count)return ENODEV;
	for(size_t c=0;c<topology->cluster_count;c++){
		clusters[c].l2=PPTT_NO_NODE;
		clusters[c].shared=true;
		clusters[c].mpidr=0;
	}
	/* A cluster's L2 is shared only when every core names the same one. */
	for(size_t i=0;i<topology->core_count;i++){
		const acpi_dt_core*core=&topology->cores[i];
		pptt_cluster*entry=clusters+core->cluster;
		int next=next_level(fdt,core->node);
		if(!geometry(context,next,"",core->mpidr,2,PPTT_CACHE_UNIFIED,&shape))next=PPTT_NO_NODE;
		if(entry->l2==PPTT_NO_NODE)entry->l2=next,entry->mpidr=core->mpidr;
		else if(entry->l2!=next)entry->shared=false;
	}
	int l3=next_level(fdt,clusters[0].l2);
	if(!geometry(context,l3,"",clusters[0].mpidr,3,PPTT_CACHE_UNIFIED,&shape))l3=PPTT_NO_NODE;
	for(size_t c=0;c<topology->cluster_count;c++)
		if(!clusters[c].shared||next_level(fdt,clusters[c].l2)!=l3)l3=PPTT_NO_NODE;
	if(l3==PPTT_NO_NODE&&geometry(context,PPTT_SYSTEM_CACHE,"",0,3,PPTT_CACHE_UNIFIED,&shape))l3=PPTT_SYSTEM_CACHE;
	size_t length=PPTT_HEADER+sizeof(pptt_processor)*(1+topology->cluster_count+topology->core_count);
	if(l3!=PPTT_NO_NODE)cache_count++;
	for(size_t c=0;c<topology->cluster_count;c++)if(clusters[c].shared&&clusters[c].l2!=PPTT_NO_NODE)cache_count++;
	for(size_t i=0;i<topology->core_count;i++){
		const acpi_dt_core*core=&topology->cores[i];
		if(geometry(context,core->node,"i-",core->mpidr,1,PPTT_CACHE_INSTRUCTION,&shape))resource_total++;
		if(geometry(context,core->node,"d-",core->mpidr,1,PPTT_CACHE_DATA,&shape))resource_total++;
		if(!clusters[core->cluster].shared&&geometry(context,next_level(fdt,core->node),"",core->mpidr,2,PPTT_CACHE_UNIFIED,&shape))
			cache_count++;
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
		(void)geometry(context,l3,"",clusters[0].mpidr,3,PPTT_CACHE_UNIFIED,&shape);
		write_cache(bytes+cache_offset,&shape,PPTT_CACHE_UNIFIED,0,id++);
		cache_offset+=(uint32_t)sizeof(pptt_cache);
	}
	for(size_t c=0;c<topology->cluster_count;c++){
		clusters[c].l2_offset=0;
		if(!clusters[c].shared||clusters[c].l2==PPTT_NO_NODE)continue;
		clusters[c].l2_offset=cache_offset;
		(void)geometry(context,clusters[c].l2,"",clusters[c].mpidr,2,PPTT_CACHE_UNIFIED,&shape);
		write_cache(bytes+cache_offset,&shape,PPTT_CACHE_UNIFIED,l3_offset,id++);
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
		const acpi_dt_core*core=&topology->cores[i];
		size_t c=core->cluster;
		uint32_t core_cache=clusters[c].l2_offset;
		count=0;
		if(!clusters[c].shared&&geometry(context,next_level(fdt,core->node),"",core->mpidr,2,PPTT_CACHE_UNIFIED,&shape)){
			core_cache=cache_offset;
			write_cache(bytes+cache_offset,&shape,PPTT_CACHE_UNIFIED,l3_offset,id++);
			cache_offset+=(uint32_t)sizeof(pptt_cache);
		}
		if(geometry(context,core->node,"i-",core->mpidr,1,PPTT_CACHE_INSTRUCTION,&shape)){
			write_cache(bytes+cache_offset,&shape,PPTT_CACHE_INSTRUCTION,core_cache,id++);
			resources[count++]=cache_offset;
			cache_offset+=(uint32_t)sizeof(pptt_cache);
		}
		if(geometry(context,core->node,"d-",core->mpidr,1,PPTT_CACHE_DATA,&shape)){
			write_cache(bytes+cache_offset,&shape,PPTT_CACHE_DATA,core_cache,id++);
			resources[count++]=cache_offset;
			cache_offset+=(uint32_t)sizeof(pptt_cache);
		}
		write_processor(
			bytes+offset,PPTT_FLAG_PROCESSOR_ID_VALID|PPTT_FLAG_IS_LEAF,cluster_offset[c],
			core->uid,resources,count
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
