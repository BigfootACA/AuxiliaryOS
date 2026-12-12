/* SPDX-License-Identifier: LGPL-3.0-or-later */

#define TAG "numa"
#include<defines.h>
#include<assert.h>
#include<errno.h>
#include<stdint.h>
#include<stddef.h>
#include<stdbool.h>
#include<stdlib.h>
#include<string.h>
#include<kernel/core/kernel.h>
#include<kernel/core/log.h>
#include<kernel/core/sections.h>
#include<kernel/core/initdata.h>
#include<kernel/core/cmdline.h>
#include<kernel/core/spinlock.h>
#include<kernel/mm/memory.h>
#include<kernel/mm/numa.h>
#include<kernel/task/cpumask.h>
#include<kernel/task/task-api.h>
#include<kernel/soc/cpu.h>
#include"numa-private.h"
#include"discovery/numa-source-private.h"

static spinlock topology_lock=spinlock_initiator;
static numa_topology_t*topology_current;
static uint64_t topology_generation;
static char numa_mode[16]="on";

static void numa_cmdline(cmdline_argument*argument){
	(void)argument;
}

REGISTER_CMDLINE(numa){
	.key="numa=",
	.type=cmd_cb_str,
	.callback.func=numa_cmdline,
	.target.ptr=numa_mode,
	.val_len=sizeof(numa_mode),
};

bool numa_disabled(void){
	return !strcmp(numa_mode,"off");
}

struct fw_node_map{
	uint32_t fw;
	int nid;
};

typedef typeof(*((numa_builder_t*)0)->memory) numa_memory_affinity_t;

static bool range_less(
	const numa_memory_affinity_t*left,const numa_memory_affinity_t*right
){
	if(left->start!=right->start)return left->start<right->start;
	if(left->end!=right->end)return left->end<right->end;
	return left->fw_nid<right->fw_nid;
}

static int range_compare(const void*left,const void*right){
	return range_less(left,right)?-1:range_less(right,left)?1:0;
}

static bool add_output_range(
	numa_topology_t*topology,size_t*capacity,uint64_t start,uint64_t end,
	int nid,numa_range_kind_t kind
){
	if(start>=end)return true;
	if(topology->nr_ranges&&
		topology->ranges[topology->nr_ranges-1].end==start&&
		topology->ranges[topology->nr_ranges-1].nid==nid&&
		topology->ranges[topology->nr_ranges-1].kind==kind){
		topology->ranges[topology->nr_ranges-1].end=end;
		return true;
	}
	if(topology->nr_ranges>=*capacity){
		size_t next=*capacity?*capacity*2U:64U;
		if(next>NUMA_MAX_AFFINITY_RANGES)next=NUMA_MAX_AFFINITY_RANGES;
		if(next<=*capacity)return false;
		numa_range_t*ranges=realloc(topology->ranges,next*sizeof(*ranges));
		if(!ranges)return false;
		topology->ranges=ranges;
		*capacity=next;
	}
	topology->ranges[topology->nr_ranges++]=(numa_range_t){
		.start=start,.end=end,.nid=nid,.kind=kind,
	};
	return true;
}

numa_builder_t*numa_builder_begin(numa_source_t source,bool enabled){
	numa_builder_t*builder=zalloc(sizeof(*builder));
	if(!builder)return NULL;
	builder->source=source;
	builder->enabled=enabled;
	return builder;
}

int numa_builder_memory(
	numa_builder_t*builder,uint32_t fw_nid,uint64_t start,uint64_t end,
	numa_range_kind_t kind
){
	if(!builder||start>=end||(start|end)&(PAGE_SIZE-1U))return EINVAL;
	if(builder->nr_memory>=NUMA_MAX_AFFINITY_RANGES)return ENOSPC;
	if(!builder->memory){
		builder->memory=calloc(NUMA_MAX_AFFINITY_RANGES,sizeof(*builder->memory));
		if(!builder->memory)return ENOMEM;
	}
	builder->memory[builder->nr_memory++]=(typeof(*builder->memory)){
		.start=start,.end=end,.fw_nid=fw_nid,.kind=kind,
	};
	builder->have_memory=true;
	return 0;
}

int numa_builder_cpu(
	numa_builder_t*builder,uint64_t firmware_id,uint32_t fw_nid,bool enabled
){
	if(!builder)return EINVAL;
	if(!builder->cpu){
		builder->cpu=calloc(NUMA_MAX_CPU_AFFINITIES,sizeof(*builder->cpu));
		if(!builder->cpu)return ENOMEM;
	}
	if(builder->nr_cpu>=NUMA_MAX_CPU_AFFINITIES){
		builder->malformed=true;
		return ENOSPC;
	}
	for(size_t i=0;i<builder->nr_cpu;i++){
		if(builder->cpu[i].firmware_id!=firmware_id)continue;
		if(builder->cpu[i].fw_nid!=fw_nid||builder->cpu[i].enabled!=enabled){
			builder->malformed=true;
			return EINVAL;
		}
		return 0;
	}
	builder->cpu[builder->nr_cpu++]=(typeof(*builder->cpu)){
		.firmware_id=firmware_id,.fw_nid=fw_nid,.enabled=enabled,
	};
	if(enabled)builder->have_cpu=true;
	return 0;
}

int numa_builder_distance(
	numa_builder_t*builder,uint32_t from,uint32_t to,uint8_t distance
){
	if(!builder||from==to||from>=NUMA_MAX_NODES||to>=NUMA_MAX_NODES||
		!distance)return EINVAL;
	if(!builder->distance){
		builder->distance=calloc(
			NUMA_MAX_NODES*NUMA_MAX_NODES,sizeof(*builder->distance)
		);
		if(!builder->distance)return ENOMEM;
	}
	for(size_t i=0;i<builder->nr_distance;i++)if(
		builder->distance[i].from==from&&builder->distance[i].to==to
	){
		if(builder->distance[i].distance!=distance){
			builder->malformed=true;
			return EINVAL;
		}
		builder->distance[i].explicit_entry=true;
		return 0;
	}
	if(builder->nr_distance>=NUMA_MAX_NODES*NUMA_MAX_NODES)return ENOSPC;
	builder->distance[builder->nr_distance++]=(typeof(*builder->distance)){
		.from=from,.to=to,.distance=distance,.explicit_entry=true,
	};
	return 0;
}

int numa_builder_generic(
	numa_builder_t*builder,uint16_t segment,uint16_t bdf,uint32_t fw_nid
){
	if(!builder)return EINVAL;
	for(size_t i=0;i<builder->nr_generic;i++){
		if(builder->generic[i].segment!=segment||
			builder->generic[i].bdf!=bdf)continue;
		if(builder->generic[i].fw_nid!=fw_nid)builder->malformed=true;
		return builder->generic[i].fw_nid==fw_nid?0:EINVAL;
	}
	if(builder->nr_generic>=NUMA_MAX_GENERIC_INITIATORS)return ENOSPC;
	if(!builder->generic){
		builder->generic=calloc(
			NUMA_MAX_GENERIC_INITIATORS,sizeof(*builder->generic)
		);
		if(!builder->generic)return ENOMEM;
	}
	builder->generic[builder->nr_generic++]=(typeof(*builder->generic)){
		.segment=segment,.bdf=bdf,.fw_nid=fw_nid,
	};
	return 0;
}

int numa_builder_unaffiliated(numa_builder_t*builder,uint64_t bytes){
	if(!builder)return EINVAL;
	if(bytes>UINT64_MAX-builder->unaffiliated_bytes)return EOVERFLOW;
	builder->unaffiliated_bytes+=bytes;
	return 0;
}

void numa_builder_abort(numa_builder_t*builder){
	if(!builder)return;
	free(builder->memory);
	free(builder->cpu);
	free(builder->distance);
	free(builder->generic);
	free(builder);
}

static int fw_id_lookup(const struct fw_node_map*map,size_t count,uint32_t fw){
	for(size_t i=0;i<count;i++)if(map[i].fw==fw)return map[i].nid;
	return NUMA_NO_NODE;
}

static int fw_id_add(struct fw_node_map**map,size_t*count,uint32_t fw){
	if(fw==NUMA_NO_PXM)return NUMA_NO_NODE;
	int nid=fw_id_lookup(*map,*count,fw);
	if(nid>=0)return nid;
	if(*count>=NUMA_MAX_NODES)return NUMA_NO_NODE;
	struct fw_node_map*next=realloc(*map,(*count+1U)*sizeof(**map));
	if(!next)return NUMA_NO_NODE;
	*map=next;
	nid=(int)*count;
	next[(*count)++]=(struct fw_node_map){.fw=fw,.nid=nid};
	return nid;
}

static int map_node(const struct fw_node_map*map,size_t count,uint32_t fw){
	return fw_id_lookup(map,count,fw);
}

static bool merge_affinities(numa_builder_t*builder){
	if(!builder->memory)return true;
	for(size_t i=1;i<builder->nr_memory;i++){
		typeof(*builder->memory)entry=builder->memory[i];
		size_t j=i;
		while(j&&range_compare(&builder->memory[j-1],&entry)>0){
			builder->memory[j]=builder->memory[j-1];
			j--;
		}
		builder->memory[j]=entry;
	}
	size_t out=0;
	for(size_t i=0;i<builder->nr_memory;i++){
		typeof(*builder->memory)*current=&builder->memory[i];
		if(current->start>=current->end||current->start%PAGE_SIZE||current->end%PAGE_SIZE)
			return false;
		if(out&&current->start<builder->memory[out-1].end){
			if(current->fw_nid!=builder->memory[out-1].fw_nid||
				current->start!=builder->memory[out-1].start||
				current->end!=builder->memory[out-1].end)return false;
			continue;
		}
		if(out&&current->start==builder->memory[out-1].end&&
			current->fw_nid==builder->memory[out-1].fw_nid&&
			current->kind==builder->memory[out-1].kind){
			builder->memory[out-1].end=current->end;
			continue;
		}
		builder->memory[out++]=*current;
	}
	builder->nr_memory=out;
	return true;
}

static int affinity_node_locked(
	numa_builder_t*builder,const struct fw_node_map*map,size_t map_count,
	uint64_t start,uint64_t end,bool*covered
){
	int nid=NUMA_NO_NODE;
	*covered=false;
	for(size_t i=0;i<builder->nr_memory;i++){
		typeof(*builder->memory)*range=&builder->memory[i];
		if(range->end<=start)continue;
		if(range->start>=end)break;
		if(range->kind!=NUMA_RANGE_AFFINITY)continue;
		*covered=true;
		int range_nid=builder->source==NUMA_SOURCE_ACPI?
			map_node(map,map_count,range->fw_nid):(int)range->fw_nid;
		if(range_nid<0)return NUMA_NO_NODE;
		if(nid==NUMA_NO_NODE)nid=range_nid;
		else if(nid!=range_nid){
			builder->malformed=true;
			return NUMA_NO_NODE;
		}
	}
	return nid;
}

static int set_distance_matrix(
	numa_builder_t*builder,numa_topology_t*topology,
	const struct fw_node_map*map,size_t map_count
){
	size_t stride=(size_t)topology->max_nid+1U;
	size_t entries=stride*stride;
	if(entries>SIZE_MAX/sizeof(uint8_t))return EOVERFLOW;
	topology->distance=malloc(entries);
	if(!topology->distance)return ENOMEM;
	for(size_t from=0;from<stride;from++)for(size_t to=0;to<stride;to++)
		topology->distance[from*stride+to]=from==to?NUMA_DIST_LOCAL:NUMA_DIST_REMOTE;
	bool invalid=false,complete=true;
	for(size_t from=0;from<stride;from++)for(size_t to=0;to<stride;to++){
		if(from==to||!topology->nodes[from].possible||
			!topology->nodes[to].possible)continue;
		bool found=false,mirrored=false;
		uint8_t value=NUMA_DIST_REMOTE;
		for(size_t i=0;i<builder->nr_distance;i++){
			const typeof(*builder->distance)*entry=&builder->distance[i];
			int mapped_from,mapped_to;
			if(builder->source==NUMA_SOURCE_ACPI){
				mapped_from=map_node(map,map_count,entry->from);
				mapped_to=map_node(map,map_count,entry->to);
			}else{
				mapped_from=entry->from<=topology->max_nid?entry->from:-1;
				mapped_to=entry->to<=topology->max_nid?entry->to:-1;
			}
			if(mapped_from==(int)from&&mapped_to==(int)to){
				found=true;
				value=entry->distance;
				break;
			}
			if(mapped_from==(int)to&&mapped_to==(int)from){
				mirrored=true;
				value=entry->distance;
			}
		}
		if(!found&&mirrored)found=true;
		if(!found)complete=false;
		if(found&&(value<=NUMA_DIST_LOCAL||value>NUMA_DIST_UNREACHABLE))invalid=true;
		topology->distance[from*stride+to]=value;
	}
	if(invalid){
		for(size_t from=0;from<stride;from++)for(size_t to=0;to<stride;to++){
			topology->distance[from*stride+to]=
				from==to?NUMA_DIST_LOCAL:NUMA_DIST_REMOTE;
		}
		log_warn("invalid NUMA distance entry, using local/remote default");
	}else if(!complete&&stride>1)
		log_warn("incomplete NUMA distance matrix, using local/remote default");
	return 0;
}

static void mark_possible_nodes(
	const numa_builder_t*builder,numa_topology_t*topology
){
	if(builder->source==NUMA_SOURCE_ACPI){
		for(unsigned nid=0;nid<topology->nr_nodes;nid++){
			topology->nodes[nid].possible=true;
			nodemask_set(&topology->possible,nid);
		}
		return;
	}
	if(!builder->enabled){
		topology->nodes[0].possible=true;
		nodemask_set(&topology->possible,0);
		return;
	}
	for(size_t i=0;i<builder->nr_memory;i++){
		unsigned nid=builder->memory[i].fw_nid;
		if(nid>=topology->nr_nodes)continue;
		topology->nodes[nid].possible=true;
		nodemask_set(&topology->possible,nid);
	}
	for(size_t i=0;i<builder->nr_cpu;i++){
		unsigned nid=builder->cpu[i].fw_nid;
		if(nid>=topology->nr_nodes)continue;
		topology->nodes[nid].possible=true;
		nodemask_set(&topology->possible,nid);
	}
	if(builder->unaffiliated_bytes){
		topology->nodes[0].possible=true;
		nodemask_set(&topology->possible,0);
	}
}

static int populate_cpu_affinities(
	numa_builder_t*builder,numa_topology_t*topology,
	const struct fw_node_map*map,size_t map_count
){
	topology->cpu_affinities=calloc(builder->nr_cpu,sizeof(*topology->cpu_affinities));
	if(builder->nr_cpu&&!topology->cpu_affinities)return ENOMEM;
	for(size_t i=0;i<builder->nr_cpu;i++){
		int nid;
		if(builder->source==NUMA_SOURCE_ACPI)
			nid=map_node(map,map_count,builder->cpu[i].fw_nid);
		else nid=builder->enabled?(int)builder->cpu[i].fw_nid:0;
		if(nid<0||nid>topology->max_nid)continue;
		topology->cpu_affinities[topology->nr_cpu_affinities++]=(numa_cpu_affinity_t){
			.firmware_id=builder->cpu[i].firmware_id,
			.nid=nid,.enabled=builder->cpu[i].enabled,
		};
		if(!builder->cpu[i].enabled)continue;
		topology->nodes[nid].has_cpu=true;
		nodemask_set(&topology->has_cpu,(unsigned)nid);
	}
	return 0;
}

static int populate_memory(
	numa_builder_t*builder,numa_topology_t*topology,size_t*range_capacity,
	const struct fw_node_map*map,size_t map_count
){
	uint64_t unaffiliated=0;
	memory_map item;
	mem_type type=MEM_AVAILABLE;
	if(mm_get_phy_map_item(&item,MEM_HEAP,0))type=MEM_HEAP;
	for(size_t index=0;mm_get_phy_map_item(&item,type,index);index++){
		uint64_t cursor=round_up(item.base,PAGE_SIZE);
		uint64_t end=round_down(item.base+item.size,PAGE_SIZE);
		while(cursor<end){
			bool covered=!builder->enabled;
			int nid=0;
			uint64_t after=end;
			for(size_t j=0;j<builder->nr_memory;j++){
				typeof(*builder->memory)*range=&builder->memory[j];
				if(range->end<=cursor)continue;
				if(range->start>=end)break;
				if(range->start>cursor)after=MIN(after,range->start);
				if(range->end>cursor)after=MIN(after,range->end);
			}
			if(after<=cursor)after=end;
			if(builder->enabled)nid=affinity_node_locked(
				builder,map,map_count,cursor,after,&covered
			);
			if(builder->malformed){
				log_warn("conflicting NUMA affinity at 0x%"FMT_H64,cursor);
				return EINVAL;
			}
			if(!covered)nid=0;
			if(!covered)unaffiliated+=after-cursor;
			if(nid<0||nid>topology->max_nid){
				log_warn(
					"NUMA range 0x%"FMT_H64"-0x%"FMT_H64
					" has invalid node %d (max %d)",
					cursor,after,nid,topology->max_nid
				);
				return EINVAL;
			}
			if(!add_output_range(
				topology,range_capacity,cursor,after,nid,NUMA_RANGE_USABLE
			))return ENOMEM;
			topology->nodes[nid].managed_bytes+=after-cursor;
			cursor=after;
		}
	}
	if(unaffiliated){
		builder->unaffiliated_bytes+=unaffiliated;
log_debug("assigned %"FMT_H64" unaffined bytes to node 0%s",
			unaffiliated,builder->enabled?"":", UMA topology has no affinity");
	}
	for(unsigned nid=0;nid<topology->nr_nodes;nid++){
		numa_node_t*node=&topology->nodes[nid];
		node->unaffiliated_bytes=builder->unaffiliated_bytes;
		node->has_memory=node->managed_bytes!=0;
		if(node->has_memory)nodemask_set(&topology->has_memory,nid);
		node->online=node->has_cpu||node->has_memory;
		if(node->online)nodemask_set(&topology->online,nid);
	}
	return 0;
}

static int populate_generic_initiators(
	numa_builder_t*builder,numa_topology_t*topology,
	const struct fw_node_map*map,size_t map_count
){
	if(!builder->nr_generic)return 0;
	topology->generic_initiators=calloc(
		builder->nr_generic,sizeof(*topology->generic_initiators)
	);
	if(!topology->generic_initiators)return ENOMEM;
	for(size_t i=0;i<builder->nr_generic;i++){
		int nid=map_node(map,map_count,builder->generic[i].fw_nid);
		if(nid<0||nid>topology->max_nid)return EINVAL;
		nodemask_set(&topology->has_generic_initiator,(unsigned)nid);
		topology->generic_initiators[topology->nr_generic_initiators++]=
			(numa_generic_initiator_t){
				.segment=builder->generic[i].segment,
				.bdf=builder->generic[i].bdf,.nid=nid,
			};
	}
	return 0;
}

static int finish_builder(numa_builder_t*builder,numa_topology_t**out){
	struct fw_node_map*map=NULL;
	size_t map_count=0,range_capacity=0;
	const char*stage="allocation";
	numa_topology_t*topology=zalloc(sizeof(*topology));
	int error=0;
	if(!topology){
		numa_builder_abort(builder);
		return ENOMEM;
	}
	topology->refs=1;
	topology->enabled=builder->enabled;
	topology->source=builder->source;
	if(!merge_affinities(builder)){
		stage="memory affinity";
		log_warn("conflicting NUMA memory affinity, falling back to UMA");
		builder->malformed=true;
	}
	if(builder->malformed){error=EINVAL;goto fail;}
	if(builder->source==NUMA_SOURCE_ACPI){
		for(size_t i=0;i<builder->nr_memory;i++)
			if(fw_id_add(&map,&map_count,builder->memory[i].fw_nid)<0){
				error=ENOSPC;
				goto fail;
			}
		for(size_t i=0;i<builder->nr_cpu;i++)
			if(fw_id_add(&map,&map_count,builder->cpu[i].fw_nid)<0){
				error=ENOSPC;
				goto fail;
			}
		for(size_t i=0;i<builder->nr_generic;i++)
			if(fw_id_add(&map,&map_count,builder->generic[i].fw_nid)<0){
				error=ENOSPC;
				goto fail;
			}
		if(!builder->enabled&&!map_count)fw_id_add(&map,&map_count,0);
		topology->nr_nodes=map_count;
		topology->max_nid=map_count?(int)map_count-1:0;
	}else{
		uint32_t highest=0;
		for(size_t i=0;i<builder->nr_memory;i++)
			highest=MAX(highest,builder->memory[i].fw_nid);
		for(size_t i=0;i<builder->nr_cpu;i++)
			highest=MAX(highest,builder->cpu[i].fw_nid);
		if(!builder->enabled)highest=0;
		topology->max_nid=(int)highest;
		topology->nr_nodes=highest+1U;
	}
	if(topology->nr_nodes>NUMA_MAX_NODES){error=E2BIG;goto fail;}
	topology->nodes=calloc(topology->nr_nodes,sizeof(*topology->nodes));
	if(!topology->nodes){error=ENOMEM;goto fail;}
	nodemask_zero(&topology->possible);
	nodemask_zero(&topology->online);
	nodemask_zero(&topology->has_cpu);
	nodemask_zero(&topology->has_memory);
	nodemask_zero(&topology->has_generic_initiator);
	cpumask_zero(&topology->online_cpus);
	for(unsigned nid=0;nid<topology->nr_nodes;nid++){
		numa_node_t*node=&topology->nodes[nid];
		node->nid=(int)nid;
		node->pxm=builder->source==NUMA_SOURCE_ACPI?
			(map_count?map[nid].fw:0):NUMA_NO_PXM;
	}
	error=populate_cpu_affinities(builder,topology,map,map_count);
	if(error)stage="CPU affinity";
	if(error)goto fail;
	error=populate_memory(builder,topology,&range_capacity,map,map_count);
	if(error)stage="memory ranges";
	if(error)goto fail;
	error=populate_generic_initiators(builder,topology,map,map_count);
	if(error)stage="generic initiators";
	if(error)goto fail;
	mark_possible_nodes(builder,topology);
	error=set_distance_matrix(builder,topology,map,map_count);
	if(error)stage="distance matrix";
	if(error)goto fail;
	error=numa_topology_validate(topology);
	if(error)stage="validation";
	if(error)goto fail;
	free(map);
	free(builder->memory);
	free(builder->cpu);
	free(builder->distance);
	free(builder->generic);
	free(builder);
	*out=topology;
	return 0;
fail:
	if(error)log_warn("cannot build NUMA topology at %s: %s",stage,strerror(error));
	free(map);
	free(topology->nodes);
	free(topology->ranges);
	free(topology->cpu_affinities);
	free(topology->generic_initiators);
	free(topology->distance);
	free(topology);
	free(builder->memory);
	free(builder->cpu);
	free(builder->distance);
	free(builder->generic);
	free(builder);
	return error;
}

numa_topology_t*numa_builder_finish(numa_builder_t**out){
	numa_topology_t*topology=NULL;
	if(!out||!*out)return NULL;
	numa_builder_t*builder=*out;
	*out=NULL;
	int error=finish_builder(builder,&topology);
	if(error)EPRET(error);
	return topology;
}

numa_topology_t*numa_topology_uma(void){
	numa_builder_t*builder=numa_builder_begin(NUMA_SOURCE_UMA,false);
	memory_map item;
	if(!builder)return NULL;
	mem_type type=MEM_AVAILABLE;
	if(mm_get_phy_map_item(&item,MEM_HEAP,0))type=MEM_HEAP;
	for(size_t index=0;mm_get_phy_map_item(&item,type,index);index++){
		uint64_t start=round_up(item.base,PAGE_SIZE);
		uint64_t end=round_down(item.base+item.size,PAGE_SIZE);
		if(start>=end)continue;
		if(numa_builder_memory(builder,0,start,end,NUMA_RANGE_USABLE)){
			numa_builder_abort(builder);
			return NULL;
		}
	}
	return numa_builder_finish(&builder);
}

int numa_topology_validate(const numa_topology_t*topology){
	if(!topology||topology->nr_nodes>NUMA_MAX_NODES||topology->max_nid<0)return EINVAL;
	if((unsigned)topology->max_nid+1U!=topology->nr_nodes&&
		topology->source!=NUMA_SOURCE_OF)return EINVAL;
	if(!topology->nodes)return EINVAL;
	size_t stride=(size_t)topology->max_nid+1U;
	if(!topology->distance||stride*stride>NUMA_MAX_NODES*NUMA_MAX_NODES)return EINVAL;
	for(unsigned nid=0;nid<topology->nr_nodes;nid++){
		const numa_node_t*node=&topology->nodes[nid];
		if(node->nid!=(int)nid||
			topology->distance[nid*stride+nid]!=NUMA_DIST_LOCAL)return EINVAL;
		if(node->has_memory&&!nodemask_test(&topology->has_memory,nid))return EINVAL;
		if(node->has_cpu&&!nodemask_test(&topology->has_cpu,nid))return EINVAL;
	}
	for(size_t i=1;i<topology->nr_ranges;i++)
		if(topology->ranges[i].start<topology->ranges[i-1].end)return EINVAL;
	for(size_t i=0;i<topology->nr_generic_initiators;i++){
		int nid=topology->generic_initiators[i].nid;
		if(nid<0||nid>(int)topology->max_nid||
			!nodemask_test(&topology->possible,(unsigned)nid)||
			!nodemask_test(&topology->has_generic_initiator,(unsigned)nid))return EINVAL;
	}
	return 0;
}

numa_topology_t*numa_topology_ref(numa_topology_t*topology){
	if(topology)__atomic_add_fetch(&topology->refs,1,__ATOMIC_RELAXED);
	return topology;
}

void numa_topology_put(numa_topology_t*topology){
	if(!topology||__atomic_sub_fetch(&topology->refs,1,__ATOMIC_ACQ_REL))return;
	free(topology->nodes);
	free(topology->ranges);
	free(topology->cpu_affinities);
	free(topology->generic_initiators);
	free(topology->distance);
	free(topology);
}

numa_topology_t*numa_topology_get(void){
	spinlock_lock(&topology_lock);
	numa_topology_t*topology=numa_topology_ref(topology_current);
	spinlock_unlock(&topology_lock);
	return topology;
}

int numa_replace_topology(numa_topology_t*topology){
	if(!topology||numa_topology_validate(topology))return EINVAL;
	numa_topology_t*old;
	spinlock_lock(&topology_lock);
	old=topology_current;
	topology->generation=++topology_generation;
	topology_current=numa_topology_ref(topology);
	spinlock_unlock(&topology_lock);
	numa_topology_put(old);
	return 0;
}

uint64_t numa_generation(void){
	spinlock_lock(&topology_lock);
	uint64_t generation=topology_generation;
	spinlock_unlock(&topology_lock);
	return generation;
}

bool numa_enabled(void){
	numa_topology_t*topology=numa_topology_get();
	bool enabled=topology&&topology->enabled;
	numa_topology_put(topology);
	return enabled;
}

int numa_max_node(void){
	numa_topology_t*topology=numa_topology_get();
	int max=topology?topology->max_nid:0;
	numa_topology_put(topology);
	return max;
}

unsigned numa_possible_nodes(void){
	numa_topology_t*topology=numa_topology_get();
	unsigned count=topology?nodemask_weight(&topology->possible):0;
	numa_topology_put(topology);
	return count;
}

unsigned numa_online_nodes(void){
	numa_topology_t*topology=numa_topology_get();
	unsigned count=topology?nodemask_weight(&topology->online):0;
	numa_topology_put(topology);
	return count;
}

int numa_node_get(int nid,numa_node_t*out){
	if(!out)return EINVAL;
	numa_topology_t*topology=numa_topology_get();
	int error=ENOENT;
	if(topology&&nid>=0&&nid<=topology->max_nid&&topology->nodes[nid].possible){
		*out=topology->nodes[nid];
		error=0;
	}
	numa_topology_put(topology);
	return error;
}

int numa_node_from_pxm(uint32_t pxm){
	numa_topology_t*topology=numa_topology_get();
	int found=NUMA_NO_NODE;
	if(topology)for(unsigned nid=0;nid<topology->nr_nodes;nid++)
		if(topology->nodes[nid].pxm==pxm){found=(int)nid;break;}
	numa_topology_put(topology);
	return found;
}

uint32_t numa_pxm_from_node(int nid){
	numa_topology_t*topology=numa_topology_get();
	uint32_t pxm=NUMA_NO_PXM;
	if(topology&&nid>=0&&nid<=topology->max_nid&&topology->nodes[nid].possible)
		pxm=topology->nodes[nid].pxm;
	numa_topology_put(topology);
	return pxm;
}

int numa_pci_nid(uint16_t segment,uint16_t bdf){
	numa_topology_t*topology=numa_topology_get();
	int nid=NUMA_NO_NODE;
	if(topology)for(size_t i=0;i<topology->nr_generic_initiators;i++)
		if(topology->generic_initiators[i].segment==segment&&
			topology->generic_initiators[i].bdf==bdf){
			nid=topology->generic_initiators[i].nid;
			break;
		}
	numa_topology_put(topology);
	return nid;
}

unsigned numa_distance(int from,int to){
	numa_topology_t*topology=numa_topology_get();
	unsigned distance=NUMA_DIST_UNREACHABLE;
	if(topology&&from>=0&&to>=0&&from<=topology->max_nid&&to<=topology->max_nid){
		size_t stride=(size_t)topology->max_nid+1U;
		distance=topology->distance[(size_t)from*stride+(size_t)to];
	}
	numa_topology_put(topology);
	return distance;
}

uint64_t numa_node_free_bytes(int nid){
	mm_zone*zone=mm_zone_for_nid(nid);
	uint64_t bytes=0;
	if(zone){
		uintn_t flags=spinlock_lock_irqsave(&zone->lock);
		bytes=(uint64_t)zone->free_pages*PAGE_SIZE;
		spinlock_unlock_irqrestore(&zone->lock,flags);
	}
	return bytes;
}

int numa_cpu_node(unsigned cpu){
	numa_topology_t*topology=numa_topology_get();
	int nid=NUMA_NO_NODE;
	if(topology)for(unsigned node=0;node<topology->nr_nodes;node++)
		if(cpumask_test(&topology->nodes[node].cpus,cpu)){nid=(int)node;break;}
	numa_topology_put(topology);
	return nid;
}

int numa_node_for_phys(uint64_t physical){
	numa_topology_t*topology=numa_topology_get();
	int nid=NUMA_NO_NODE;
	if(topology)for(size_t i=0;i<topology->nr_ranges;i++){
		const numa_range_t*range=&topology->ranges[i];
		if(physical<range->start)break;
		if(physical<range->end&&range->kind==NUMA_RANGE_USABLE){
			nid=range->nid;
			break;
		}
	}
	numa_topology_put(topology);
	return nid;
}

int numa_node_for_range(uint64_t start,uint64_t end){
	if(start>=end)return NUMA_NO_NODE;
	numa_topology_t*topology=numa_topology_get();
	int nid=NUMA_NO_NODE;
	uint64_t cursor=start;
	if(topology)while(cursor<end){
		int found=NUMA_NO_NODE;
		for(size_t i=0;i<topology->nr_ranges;i++){
			const numa_range_t*range=&topology->ranges[i];
			if(range->end<=cursor)continue;
			if(range->start>=end)break;
			if(range->kind!=NUMA_RANGE_USABLE||range->start>cursor)break;
			found=range->nid;
			cursor=MIN(end,range->end);
			break;
		}
		if(found==NUMA_NO_NODE){nid=NUMA_NO_NODE;break;}
		if(nid==NUMA_NO_NODE)nid=found;
		else if(nid!=found){nid=NUMA_NO_NODE;break;}
	}
	numa_topology_put(topology);
	return nid;
}

int numa_nearest_memory_node(int from,const nodemask_t*allowed){
	numa_topology_t*topology=numa_topology_get();
	int best=NUMA_NO_NODE;
	unsigned best_distance=UINT32_MAX;
	if(topology)for(unsigned nid=0;nid<topology->nr_nodes;nid++){
		if(!topology->nodes[nid].has_memory)continue;
		if(allowed&&!nodemask_test(allowed,nid))continue;
		unsigned distance=NUMA_DIST_REMOTE;
		if(from>=0&&from<=topology->max_nid){
			size_t stride=(size_t)topology->max_nid+1U;
			distance=topology->distance[(size_t)from*stride+nid];
		}
		if(distance==NUMA_DIST_UNREACHABLE)continue;
		if(distance<best_distance||(distance==best_distance&&(best<0||nid<(unsigned)best))){
			best=(int)nid;
			best_distance=distance;
		}
	}
	numa_topology_put(topology);
	return best;
}

void numa_memory_mask(nodemask_t*mask){
	if(!mask)return;
	numa_topology_t*topology=numa_topology_get();
	if(topology)nodemask_copy(mask,&topology->has_memory);
	else nodemask_zero(mask);
	numa_topology_put(topology);
}

void numa_cpu_mask(cpumask_t*mask){
	if(!mask)return;
	numa_topology_t*topology=numa_topology_get();
	if(topology)cpumask_copy(mask,&topology->online_cpus);
	else cpumask_zero(mask);
	numa_topology_put(topology);
}

void numa_node_cpu_mask(int nid,cpumask_t*mask){
	if(!mask)return;
	cpumask_zero(mask);
	numa_topology_t*topology=numa_topology_get();
	if(topology&&nid>=0&&nid<=topology->max_nid)
		cpumask_copy(mask,&topology->nodes[nid].cpus);
	numa_topology_put(topology);
}

static numa_topology_t*topology_clone(const numa_topology_t*source){
	size_t stride=(size_t)source->max_nid+1U;
	numa_topology_t*copy=zalloc(sizeof(*copy));
	if(!copy)return NULL;
	*copy=*source;
	copy->refs=1;
	copy->nodes=malloc(source->nr_nodes*sizeof(*copy->nodes));
	copy->ranges=malloc(source->nr_ranges*sizeof(*copy->ranges));
	copy->cpu_affinities=malloc(source->nr_cpu_affinities*sizeof(*copy->cpu_affinities));
	copy->generic_initiators=malloc(
		source->nr_generic_initiators*sizeof(*copy->generic_initiators)
	);
	copy->distance=malloc(stride*stride*sizeof(*copy->distance));
	if(!copy->nodes||(source->nr_ranges&&!copy->ranges)||
		(source->nr_cpu_affinities&&!copy->cpu_affinities)||
		(source->nr_generic_initiators&&!copy->generic_initiators)||
		!copy->distance){
		free(copy->nodes);
		free(copy->ranges);
		free(copy->cpu_affinities);
		free(copy->generic_initiators);
		free(copy->distance);
		free(copy);
		return NULL;
	}
	memcpy(copy->nodes,source->nodes,source->nr_nodes*sizeof(*copy->nodes));
	if(source->nr_ranges)memcpy(
		copy->ranges,source->ranges,source->nr_ranges*sizeof(*copy->ranges)
	);
	if(source->nr_cpu_affinities)memcpy(
		copy->cpu_affinities,source->cpu_affinities,
		source->nr_cpu_affinities*sizeof(*copy->cpu_affinities)
	);
	if(source->nr_generic_initiators)memcpy(
		copy->generic_initiators,source->generic_initiators,
		source->nr_generic_initiators*sizeof(*copy->generic_initiators)
	);
	memcpy(copy->distance,source->distance,stride*stride*sizeof(*copy->distance));
	return copy;
}

static int affinity_for_firmware(const numa_topology_t*topology,uint64_t id){
	for(size_t i=0;i<topology->nr_cpu_affinities;i++)
		if(topology->cpu_affinities[i].enabled&&topology->cpu_affinities[i].firmware_id==id)
			return topology->cpu_affinities[i].nid;
	return NUMA_NO_NODE;
}

int numa_bind_cpus(void){
	numa_topology_t*current=numa_topology_get();
	if(!current)return ENOENT;
	numa_topology_t*copy=topology_clone(current);
	numa_topology_put(current);
	if(!copy)return ENOMEM;
	nodemask_zero(&copy->has_cpu);
	nodemask_zero(&copy->online);
	for(unsigned nid=0;nid<copy->nr_nodes;nid++){
		numa_node_t*node=&copy->nodes[nid];
		cpumask_zero(&node->cpus);
		node->has_cpu=false;
		node->online=node->has_memory;
		if(node->online)nodemask_set(&copy->online,nid);
	}
	cpumask_zero(&copy->online_cpus);
	for(size_t index=0;index<ARRAYLEN(cpus_virt_map)&&index<CPUMASK_MAX_CPUS;index++){
		cpu*processor=cpus_virt_map[index];
		if(!processor||processor->status==CPU_INVALID)continue;
		int nid=affinity_for_firmware(copy,processor->cpu_id);
		if(nid<0&&nodemask_weight(&copy->possible)==1)
			nid=nodemask_first(&copy->possible);
		if(nid<0||nid>copy->max_nid)continue;
		__atomic_store_n(&processor->numa_nid,nid,__ATOMIC_RELAXED);
		cpumask_set(&copy->nodes[nid].cpus,(unsigned)index);
		copy->nodes[nid].has_cpu=true;
		nodemask_set(&copy->has_cpu,(unsigned)nid);
		copy->nodes[nid].online=true;
		nodemask_set(&copy->online,(unsigned)nid);
		if(processor->status==CPU_RUNNING)cpumask_set(&copy->online_cpus,(unsigned)index);
	}
	int error=numa_replace_topology(copy);
	numa_topology_put(copy);
	if(!error)sched_numa_topology_update();
	return error;
}

void numa_early_init(void){
	if(topology_current)return;
	numa_topology_t*topology=NULL;
	bool enabled=!numa_disabled();
	if(enabled&&strcmp(numa_mode,"on")){
		log_warn("unsupported NUMA mode %s, disabling",numa_mode);
		enabled=false;
	}
	if(!enabled){
		topology=numa_topology_uma();
		if(!topology)panic("cannot build UMA topology");
		topology->enabled=false;
	}else{
		int best=-1;
		FOREACH_INITDATA(INITDATA_NUMA_SOURCE,item){
			const numa_source_ops_t*ops=item.data->value;
			if(ops&&ops->priority>best)best=ops->priority;
		}
		for(int priority=best;priority>=0&&!topology;priority--){
			FOREACH_INITDATA(INITDATA_NUMA_SOURCE,item){
				const numa_source_ops_t*ops=item.data->value;
				numa_builder_t*builder=NULL;
				if(!ops||ops->priority!=priority||!ops->discover)continue;
				int error=ops->discover(&builder);
				if(error==ENODEV){
					numa_builder_abort(builder);
					continue;
				}
				if(!builder){
					log_warn("NUMA source %s returned no builder",ops->name);
					break;
				}
				if(error){
					log_warn(
						"NUMA source %s failed: %s",
						ops->name,strerror(error)
					);
					numa_builder_abort(builder);
					break;
				}
				topology=numa_builder_finish(&builder);
				if(!topology)
					log_warn(
						"NUMA source %s produced invalid topology",
						ops->name
					);
				break;
			}
		}
		if(!topology){
			topology=numa_topology_uma();
			if(topology)
log_debug("NUMA topology unavailable, using UMA");
		}
	}
	if(!topology)panic("cannot initialize NUMA topology");
	if(numa_replace_topology(topology))panic("cannot publish NUMA topology");
	numa_topology_put(topology);
	topology=numa_topology_get();
	if(topology){
		log_info(
			"NUMA %s source=%s nodes=%u online=%u generation=%"FMT_H64,
			topology->enabled?"enabled":"disabled",
			topology->source==NUMA_SOURCE_ACPI?"acpi":
				topology->source==NUMA_SOURCE_OF?"of":"uma",
			topology->nr_nodes,nodemask_weight(&topology->online),topology->generation
		);
		numa_topology_put(topology);
	}
}
