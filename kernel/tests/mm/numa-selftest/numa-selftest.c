/* SPDX-License-Identifier: LGPL-3.0-or-later */

#include"../mm-selftest/mm-selftest-private.h"
#include<kernel/mm/nodemask.h>
#include<kernel/task/cpumask.h>
#include<kernel/mm/numa.h>
#include"../../../mm/numa/numa-private.h"

static bool first_usable_pages(uint64_t*base,size_t pages){
	memory_map item;
	mem_type type=MEM_AVAILABLE;
	if(mm_get_phy_map_item(&item,MEM_HEAP,0))type=MEM_HEAP;
	for(size_t i=0;mm_get_phy_map_item(&item,type,i);i++){
		uint64_t start=round_up(item.base,PAGE_SIZE);
		uint64_t end=round_down(item.base+item.size,PAGE_SIZE);
		if(end-start<(uint64_t)pages*PAGE_SIZE)continue;
		*base=start;
		return true;
	}
	return false;
}

static void test_masks(void){
	nodemask_t nodes,other;
	cpumask_t cpus;
	char text[512];
	nodemask_zero(&nodes);
	check(nodemask_empty(&nodes),"an empty node mask reports empty");
	nodemask_set(&nodes,1);
	nodemask_set(&nodes,3);
	nodemask_set(&nodes,200);
	check(nodemask_weight(&nodes)==3,"node mask weight counts sparse bits");
	check(nodemask_first(&nodes)==1&&nodemask_next(&nodes,1)==3,
		"node mask iteration is ordered");
	check(nodemask_format_list(&nodes,text,sizeof(text))==7&&
		!strcmp(text,"1,3,200"),"node list formatting");
	nodemask_copy(&other,&nodes);
	check(nodemask_equal(&nodes,&other),"node mask copies");
	nodemask_clear(&other,3);
	nodemask_andnot(&other,&nodes,&other);
	check(nodemask_weight(&other)==1&&nodemask_test(&other,3),"node mask andnot");
	check(nodemask_parse_list("0,2-4",&nodes)&&nodemask_weight(&nodes)==4,"node list parsing");
	check(!nodemask_parse_list("3-2",&nodes),"node list rejects reversed ranges");
	cpumask_zero(&cpus);
	cpumask_set(&cpus,7);
	check(cpumask_format_list(&cpus,text,sizeof(text))==1&&
		!strcmp(text,"7"),"cpu list formatting");
	check(cpumask_format_hex(&cpus,text,sizeof(text))&&!strcmp(text,"80"),"cpu hex formatting");
}

static void test_uma(void){
	numa_topology_t*topology=numa_topology_uma();
	check(topology&&!topology->enabled,"UMA topology is present and disabled");
	check(topology&&topology->max_nid==0&&topology->nodes[0].has_memory,
		"UMA places usable RAM on node zero");
	check(topology&&topology->distance[0]==NUMA_DIST_LOCAL,"UMA diagonal is local");
	numa_topology_put(topology);
}

static void test_sparse_and_distance(void){
	uint64_t base=0;
	check(first_usable_pages(&base,4),"test needs four usable pages");
	if(!base)return;
	numa_builder_t*builder=numa_builder_begin(NUMA_SOURCE_OF,true);
	check(builder!=NULL,"start a sparse topology builder");
	if(!builder)return;
	check(!numa_builder_memory(
		builder,5,base,base+2U*PAGE_SIZE,NUMA_RANGE_AFFINITY
	),"record sparse memory affinity");
	check(!numa_builder_cpu(builder,7,5,true),"record a sparse CPU affinity");
	check(!numa_builder_cpu(builder,8,0,true),"record a second CPU affinity");
	for(uint32_t from=0;from<6;from++)for(uint32_t to=0;to<6;to++)if(from!=to)
		numa_builder_distance(builder,from,to,(uint8_t)(from==0?20:40));
	numa_topology_t*topology=numa_builder_finish(builder);
	check(topology&&topology->enabled&&topology->max_nid==5,
		"sparse device-tree node IDs stay sparse");
	check(topology&&nodemask_weight(&topology->possible)==2&&
		nodemask_test(&topology->possible,0)&&nodemask_test(&topology->possible,5),
		"sparse topology only marks present node IDs possible");
	check(topology&&topology->nodes[5].has_memory,"sparse node owns its memory affinity");
	check(topology&&topology->nodes[5].has_cpu&&topology->nodes[0].has_cpu,
		"CPU affinities are retained");
	check(topology&&topology->distance[0*6U+5]==20&&
		topology->distance[5*6U+0]==40,"directed distances are preserved");
	numa_topology_put(topology);
}

static void test_snapshot(void){
	numa_topology_t*first=numa_topology_get();
	numa_topology_t*second=numa_topology_get();
	check(first&&second&&first==second,"published topology is shared");
	check(first&&first->generation==numa_generation(),"snapshot generation is current");
	check(first&&second&&first->distance==second->distance,"snapshot contents are immutable");
	numa_topology_put(second);
	numa_topology_put(first);
}

static void test_rejection(void){
	uint64_t base=0;
	check(first_usable_pages(&base,2),"test needs two usable pages");
	if(!base)return;
	numa_builder_t*builder=numa_builder_begin(NUMA_SOURCE_OF,true);
	check(builder!=NULL,"start a conflicting topology builder");
	if(!builder)return;
	numa_builder_memory(builder,0,base,base+2U*PAGE_SIZE,NUMA_RANGE_AFFINITY);
	numa_builder_memory(builder,1,base+PAGE_SIZE,base+2U*PAGE_SIZE,NUMA_RANGE_AFFINITY);
	check(!numa_builder_finish(builder),"overlapping different-node affinity is rejected");
	builder=numa_builder_begin(NUMA_SOURCE_OF,true);
	if(!builder)return;
	numa_builder_memory(builder,0,base,base+PAGE_SIZE,NUMA_RANGE_AFFINITY);
	numa_builder_cpu(builder,9,1,true);
	numa_builder_distance(builder,0,1,NUMA_DIST_LOCAL);
	numa_topology_t*topology=numa_builder_finish(builder);
	check(topology&&topology->distance[0*2U+1]==NUMA_DIST_REMOTE,
		"invalid distance falls back without losing memory");
	numa_topology_put(topology);
}

void test_numa(void){
	test_masks();
	test_uma();
	test_sparse_and_distance();
	test_rejection();
	test_snapshot();
}
