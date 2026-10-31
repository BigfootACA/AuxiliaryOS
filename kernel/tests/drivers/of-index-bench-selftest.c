/* SPDX-License-Identifier: LGPL-3.0-or-later */
#define TAG "fdt-scan-bench"
#include<defines.h>
#include<errno.h>
#include<stdbool.h>
#include<stdint.h>
#include<stdlib.h>
#include<string.h>
#include<hashmap.h>
#include<libfdt.h>
#include<kernel/core/of-tree.h>
#include<kernel/core/driver.h>
#include<kernel/core/log.h>
#include<kernel/time/timer.h>
#include<kernel/tests/selftest.h>
#include"of-fixture.h"

#define BENCH_SAMPLES 9

static volatile uint64_t sink;

static uint64_t walk(fdt blob){
	int depth=-1,offset=-1;
	uint64_t start=timer_read_tick(),count=0;
	while((offset=fdt_next_node(blob,offset,&depth))>=0&&depth>=0)count++;
	sink=count;
	return timer_read_tick()-start;
}

static uint64_t scan(of_tree*tree,fdt blob){
	int depth=-1,offset=-1;
	uint64_t start=timer_read_tick(),sum=0;
	while((offset=fdt_next_node(blob,offset,&depth))>=0&&depth>=0){
		of_node node,parent;
		uint64_t base=0,size=0;
		uint32_t nid=0;
		if(of_tree_get_node(tree,offset,&node))continue;
		sum+=of_is_enabled(&node);
		sum+=!of_get_numa_id(&node,&nid);
		if(!of_get_parent(&node,&parent))sum+=(unsigned)of_get_address_cells(&parent);
		of_get_reg(&node,0,&base,&size);sum+=base+size;
		int count=of_count_string(&node,"compatible");
		if(count>0){
			char*name=of_get_name(&node,NULL);
			if(name){sum+=hash_string(name);free(name);}
		}
		for(int i=0;i<count;i++){
			const char*name=of_property_string(&node,"compatible",i,NULL);
			if(name)sum+=driver_find_by_compatible(name,(int)strlen(name),NULL)!=NULL;
		}
		struct device**slot=of_node_device_slot(&node);
		sum+=slot&&*slot;
	}
	sink=sum;
	return timer_read_tick()-start;
}

static uint64_t topology(of_node*nodes,uint32_t*phandles,size_t count,bool handles){
	uint64_t start=timer_read_tick(),sum=0;
	for(size_t i=0;i<count;i++){
		of_node parent;
		if(!handles)sum+=!of_get_parent(&nodes[i],&parent);
		else if(phandles[i])sum+=!of_find_node_by_phandle(&nodes[i],phandles[i],&parent);
	}
	sink=sum;
	return timer_read_tick()-start;
}

static uint64_t microseconds(uint64_t ticks){
	return ticks*1000000/timer_read_freq();
}

static uint64_t median(uint64_t*samples){
	for(unsigned i=1;i<BENCH_SAMPLES;i++){
		uint64_t value=samples[i];
		unsigned j=i;
		while(j&&samples[j-1]>value){samples[j]=samples[j-1];j--;}
		samples[j]=value;
	}
	return samples[BENCH_SAMPLES/2];
}

static of_tree*build_median(fdt blob,of_backend backend,uint64_t*elapsed){
	of_tree*tree=NULL;
	uint64_t samples[BENCH_SAMPLES];
	for(unsigned i=0;i<BENCH_SAMPLES;i++){
		of_tree_destroy(tree);
		uint64_t start=timer_read_tick();
		tree=of_tree_create(blob,backend);
		samples[i]=timer_read_tick()-start;
		if(!tree)return NULL;
	}
	*elapsed=median(samples);
	return tree;
}

static int bench_backend(fdt blob,fdt medium,of_backend backend,uint64_t unit,uint64_t reference_sum){
	of_tree*index=NULL,*half=NULL;
	of_node*nodes=NULL;
	uint32_t*phandles=NULL;
	of_tree_stats stats,half_stats;
	int r=0;
	const char*name=backend==OF_BACKEND_INDEX?"index":"unflattened";
	uint64_t half_build,build;
	half=build_median(medium,backend,&half_build);
	index=build_median(blob,backend,&build);
	if(!half||!index){r=errno?:ENOMEM;goto done;}
	of_tree_get_stats(index,&stats);of_tree_get_stats(half,&half_stats);
	nodes=malloc(stats.nodes*sizeof(*nodes));
	phandles=malloc(stats.nodes*sizeof(*phandles));
	if(!nodes||!phandles){r=ENOMEM;goto done;}
	int offset=-1,depth=-1;
	size_t position=0;
	while((offset=fdt_next_node(blob,offset,&depth))>=0&&depth>=0){
		of_tree_get_node(index,offset,&nodes[position]);
		phandles[position++]=fdt_get_phandle(blob,offset);
	}
	uint64_t after=UINT64_MAX,parents=UINT64_MAX,handles=UINT64_MAX;
	for(unsigned i=0;i<4;i++){
		after=MIN(after,scan(index,blob));
		if(sink!=reference_sum){r=EIO;goto done;}
		parents=MIN(parents,topology(nodes,phandles,position,false));
		handles=MIN(handles,topology(nodes,phandles,position,true));
	}
	/* Counted construction work and elapsed scaling both reject the old N^2 builder. */
	bool linear=stats.build_steps*half_stats.nodes*10<=
		half_stats.build_steps*stats.nodes*15;
	bool scale=build<=half_build*7/2+timer_read_freq()/1000;
	unsigned construction=backend==OF_BACKEND_INDEX?3:10;
	bool budget=unit&&build<=unit*construction&&after<=unit*30&&
		parents<=unit&&handles<=unit&&after<timer_read_freq()/20;
	log_info("%s nodes=%zu props=%zu bytes=%zu steps=%llu half_steps=%llu",
		name,stats.nodes,stats.properties,stats.bytes,(unsigned long long)stats.build_steps,
		(unsigned long long)half_stats.build_steps);
	log_info("%s median us walk=%llu build=%llu half_build=%llu scan=%llu parent=%llu phandle=%llu",
		name,(unsigned long long)microseconds(unit),(unsigned long long)microseconds(build),
		(unsigned long long)microseconds(half_build),
		(unsigned long long)microseconds(after),(unsigned long long)microseconds(parents),
		(unsigned long long)microseconds(handles));
	log_info("%s budget=%s scaling=%s",name,budget?"PASS":"FAIL",linear&&scale?"PASS":"FAIL");
	r=budget&&linear&&scale?0:EIO;
done:
	of_tree_destroy(index);of_tree_destroy(half);
	free(nodes);free(phandles);
	return r;
}

static int bench(void){
	fdt blob=NULL,medium=NULL;
	of_tree*reference=NULL;
	int r=of_fixture_load("large",&blob);
	if(r)return r;
	if((r=of_fixture_load("medium",&medium)))goto done;
	uint64_t unit=UINT64_MAX;
	for(unsigned i=0;i<8;i++)unit=MIN(unit,walk(blob));
	reference=of_tree_create(blob,OF_BACKEND_BLOB);
	if(!reference){r=errno?:ENOMEM;goto done;}
	uint64_t before=scan(reference,blob),reference_sum=sink;
	log_info("baseline us scan=%llu exceeds_budget=%s",
		(unsigned long long)microseconds(before),before>unit*30?"yes":"no");
	r=bench_backend(blob,medium,OF_BACKEND_INDEX,unit,reference_sum);
	if(!r)r=bench_backend(blob,medium,OF_BACKEND_UNFLATTENED,unit,reference_sum);
done:
	of_tree_destroy(reference);free(blob);free(medium);
	return r;
}

REGISTER_DRIVER_SELFTEST(of_index_bench,"fdt-scan-bench",
	"OF scan budgets and construction scaling",bench,SELFTEST_EXPLICIT);
