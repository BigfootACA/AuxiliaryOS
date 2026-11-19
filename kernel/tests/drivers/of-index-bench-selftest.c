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
#define BENCH_ROUNDS 7
#define BENCH_CHUNK_ITEMS 32
#define BENCH_MAX_CHUNKS 256
#define RATE_SCALE 1024

static volatile uint64_t sink;
static uint64_t parent_steps,handle_steps;

/*
 * The budgets compare one operation against a baseline walk, but a shared
 * host can hold the guest off the CPU for milliseconds and the baseline is
 * taken far away from the operation. Two defences keep the comparison
 * meaningful: every operation is measured in short chunks so a stall only
 * touches the chunks it lands in, and the baseline is re-measured next to
 * every operation so both see the same host conditions.
 */
typedef struct bench_rate{
	uint64_t ticks[BENCH_MAX_CHUNKS];
	uint64_t items[BENCH_MAX_CHUNKS];
	unsigned chunks;
	uint64_t total;
	uint64_t start;
}bench_rate;

/* The measurements never nest, so one shared recorder keeps them off the
 * kernel stack, which is far too small for the chunk history. */
static bench_rate bench_recorder;
static uint64_t rate_buffer[BENCH_MAX_CHUNKS];

static void rate_begin(void){
	memset(&bench_recorder,0,sizeof(bench_recorder));
	bench_recorder.start=timer_read_tick();
}

static void rate_end(uint64_t items){
	uint64_t now=timer_read_tick(),ticks=now-bench_recorder.start;
	bench_recorder.start=now;
	if(!items)return;
	if(bench_recorder.chunks<BENCH_MAX_CHUNKS){
		bench_recorder.ticks[bench_recorder.chunks]=ticks;
		bench_recorder.items[bench_recorder.chunks]=items;
		bench_recorder.chunks++;
	}
	bench_recorder.total+=items;
}

/* Total cost of the operation, estimated from the median chunk rate: a
 * host stall only inflates the chunks it lands in, so the median keeps
 * tracking the guest's own cost while a real slowdown hits every chunk. */
static uint64_t rate_total(void){
	if(!bench_recorder.chunks||!bench_recorder.total)return 0;
	for(unsigned i=0;i<bench_recorder.chunks;i++)
		rate_buffer[i]=(bench_recorder.ticks[i]*RATE_SCALE)/bench_recorder.items[i];
	for(unsigned i=1;i<bench_recorder.chunks;i++){
		uint64_t value=rate_buffer[i];
		unsigned j=i;
		while(j&&rate_buffer[j-1]>value){rate_buffer[j]=rate_buffer[j-1];j--;}
		rate_buffer[j]=value;
	}
	uint64_t median=rate_buffer[bench_recorder.chunks/2];
	return (median*bench_recorder.total)/RATE_SCALE;
}

static uint64_t walk(fdt blob){
	int depth=-1,offset=-1;
	uint64_t visited=0;
	rate_begin();
	while((offset=fdt_next_node(blob,offset,&depth))>=0&&depth>=0){
		visited++;
		if(!(visited%BENCH_CHUNK_ITEMS))rate_end(BENCH_CHUNK_ITEMS);
	}
	rate_end(visited%BENCH_CHUNK_ITEMS);
	sink=visited;
	return rate_total();
}

static uint64_t scan(of_tree*tree,fdt blob,uint64_t*steps){
	int depth=-1,offset=-1;
	uint64_t visited=0,sum=0;
	rate_begin();
	while((offset=fdt_next_node(blob,offset,&depth))>=0&&depth>=0){
		visited++;
		if(!(visited%BENCH_CHUNK_ITEMS))rate_end(BENCH_CHUNK_ITEMS);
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
	if(steps)*steps=visited;
	rate_end(visited%BENCH_CHUNK_ITEMS);
	sink=sum;
	return rate_total();
}

static uint64_t topology(of_node*nodes,uint32_t*phandles,size_t count,bool handles){
	uint64_t sum=0;
	rate_begin();
	for(size_t i=0;i<count;i++){
		of_node parent;
		if(!handles){
			parent_steps++;
			sum+=!of_get_parent(&nodes[i],&parent);
		}else if(phandles[i]){
			handle_steps++;
			sum+=!of_find_node_by_phandle(&nodes[i],phandles[i],&parent);
		}
		if(!((i+1)%BENCH_CHUNK_ITEMS))rate_end(BENCH_CHUNK_ITEMS);
	}
	rate_end(count%BENCH_CHUNK_ITEMS);
	sink=sum;
	return rate_total();
}

static uint64_t microseconds(uint64_t ticks){
	return ticks*1000000/timer_read_freq();
}

static uint64_t median(uint64_t*samples,unsigned count){
	for(unsigned i=1;i<count;i++){
		uint64_t value=samples[i];
		unsigned j=i;
		while(j&&samples[j-1]>value){samples[j]=samples[j-1];j--;}
		samples[j]=value;
	}
	return samples[count/2];
}

/* Cost of an operation relative to the baseline walk measured next to it. */
static uint64_t ratio_of(uint64_t value,uint64_t base){
	if(!base)return UINT64_MAX;
	return (value*RATE_SCALE)/base;
}

static of_tree*build_median(fdt blob,of_backend backend,uint64_t*steps){
	of_tree*tree=NULL;
	uint64_t samples[BENCH_SAMPLES];
	for(unsigned i=0;i<BENCH_SAMPLES;i++){
		of_tree_destroy(tree);
		tree=of_tree_create(blob,backend);
		if(!tree)return NULL;
		of_tree_stats stats;
		of_tree_get_stats(tree,&stats);
		samples[i]=stats.build_steps;
	}
	*steps=median(samples,BENCH_SAMPLES);
	return tree;
}

static int bench_backend(fdt blob,fdt medium,of_backend backend,uint64_t reference_sum){
	of_tree*index=NULL,*half=NULL;
	of_node*nodes=NULL;
	uint32_t*phandles=NULL;
	of_tree_stats stats,half_stats;
	int r=0;
	const char*name=backend==OF_BACKEND_BLOB?"blob":
		backend==OF_BACKEND_INDEX?"index":"unflattened";
	uint64_t half_steps,steps;
	half=build_median(medium,backend,&half_steps);
	index=build_median(blob,backend,&steps);
	if(!half||!index){r=errno?:ENOMEM;goto done;}
	of_tree_get_stats(index,&stats);of_tree_get_stats(half,&half_stats);
	size_t capacity=0,phandle_count=0;
	int offset=-1,depth=-1;
	while((offset=fdt_next_node(blob,offset,&depth))>=0&&depth>=0)capacity++;
	nodes=malloc(capacity*sizeof(*nodes));
	phandles=malloc(capacity*sizeof(*phandles));
	if(!nodes||!phandles){r=ENOMEM;goto done;}
	offset=-1;
	depth=-1;
	size_t position=0;
	while((offset=fdt_next_node(blob,offset,&depth))>=0&&depth>=0){
		of_tree_get_node(index,offset,&nodes[position]);
		phandles[position++]=fdt_get_phandle(blob,offset);
		if(phandles[position-1])phandle_count++;
	}
	uint64_t walk_t[BENCH_ROUNDS],scan_t[BENCH_ROUNDS];
	uint64_t parent_t[BENCH_ROUNDS],handle_t[BENCH_ROUNDS];
	uint64_t scan_count=0,parent_count=0,handle_count=0,scan_steps=0;
	for(unsigned i=0;i<BENCH_ROUNDS;i++){
		walk_t[i]=walk(blob);
		scan_steps=parent_steps=handle_steps=0;
		scan_t[i]=scan(index,blob,&scan_steps);
		scan_count=MAX(scan_count,scan_steps);
		if(sink!=reference_sum){r=EIO;goto done;}
		parent_steps=0;
		parent_t[i]=topology(nodes,phandles,position,false);
		parent_count=MAX(parent_count,parent_steps);
		handle_steps=0;
		handle_t[i]=topology(nodes,phandles,position,true);
		handle_count=MAX(handle_count,handle_steps);
	}
	uint64_t scan_ratio[BENCH_ROUNDS],parent_ratio[BENCH_ROUNDS];
	uint64_t handle_ratio[BENCH_ROUNDS];
	for(unsigned i=0;i<BENCH_ROUNDS;i++){
		scan_ratio[i]=ratio_of(scan_t[i],walk_t[i]);
		parent_ratio[i]=ratio_of(parent_t[i],walk_t[i]);
		handle_ratio[i]=ratio_of(handle_t[i],walk_t[i]);
	}
	uint64_t scan_med=median(scan_ratio,BENCH_ROUNDS);
	uint64_t parent_med=median(parent_ratio,BENCH_ROUNDS);
	uint64_t handle_med=median(handle_ratio,BENCH_ROUNDS);
	/* Counted work for both sizes rejects the old N^2 builder. */
	bool linear=stats.build_steps*half_stats.nodes*10<=
		half_stats.build_steps*stats.nodes*15;
	bool counted=scan_count==position&&parent_count==position&&handle_count==phandle_count;
	bool budget=counted&&half_steps>0&&scan_med<=30*RATE_SCALE&&
		parent_med<=RATE_SCALE&&handle_med<=RATE_SCALE;
	log_debug("%s nodes=%zu props=%zu bytes=%zu steps=%llu half_steps=%llu",
		name,stats.nodes,stats.properties,stats.bytes,(unsigned long long)stats.build_steps,
		(unsigned long long)half_stats.build_steps);
	log_debug("%s median us walk=%llu scan=%llu parent=%llu phandle=%llu",
		name,(unsigned long long)microseconds(median(walk_t,BENCH_ROUNDS)),
		(unsigned long long)microseconds(median(scan_t,BENCH_ROUNDS)),
		(unsigned long long)microseconds(median(parent_t,BENCH_ROUNDS)),
		(unsigned long long)microseconds(median(handle_t,BENCH_ROUNDS)));
	log_debug("%s ratio walk=1 scan=%llu parent=%llu phandle=%llu",
		name,(unsigned long long)(scan_med*1000/RATE_SCALE),
		(unsigned long long)(parent_med*1000/RATE_SCALE),
		(unsigned long long)(handle_med*1000/RATE_SCALE));
	log_debug("scan_steps=%llu parent_steps=%llu handle_steps=%llu position=%zu phandles=%zu",
		(unsigned long long)scan_count,(unsigned long long)parent_count,
		(unsigned long long)handle_count,position,phandle_count);
	log_debug("%s budget=%s scaling=%s",name,budget?"PASS":"FAIL",linear?"PASS":"FAIL");
	r=budget&&linear?0:EIO;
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
	reference=of_tree_create(blob,OF_BACKEND_BLOB);
	if(!reference){r=errno?:ENOMEM;goto done;}
	uint64_t unit=walk(blob);
	uint64_t before=scan(reference,blob,NULL),reference_sum=sink;
	log_debug("baseline us scan=%llu walk=%llu exceeds_budget=%s",
		(unsigned long long)microseconds(before),(unsigned long long)microseconds(unit),
		before>unit*30?"yes":"no");
	r=bench_backend(blob,medium,OF_BACKEND_BLOB,reference_sum);
	int error=bench_backend(blob,medium,OF_BACKEND_INDEX,reference_sum);
	if(!r)r=error;
	error=bench_backend(blob,medium,OF_BACKEND_UNFLATTENED,reference_sum);
	if(!r)r=error;
done:
	of_tree_destroy(reference);free(blob);free(medium);
	return r;
}

REGISTER_DRIVER_SELFTEST(of_index_bench,"fdt-scan-bench",
	"OF scan budgets and construction scaling",bench,SELFTEST_EXPLICIT);
