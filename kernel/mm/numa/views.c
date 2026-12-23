/* SPDX-License-Identifier: LGPL-3.0-or-later */

#define TAG "numa"
#include<defines.h>
#include<errno.h>
#include<stdint.h>
#include<stddef.h>
#include<stdbool.h>
#include<stdlib.h>
#include<string.h>
#include<stdio.h>
#include<kernel/core/kernel.h>
#include<kernel/core/log.h>
#include<kernel/core/initdata.h>
#include<kernel/core/sections.h>
#include<kernel/core/spinlock.h>
#include<kernel/fs/sysfs.h>
#include<kernel/ipc/ipcbus.h>
#include<kernel/ipc/kobject-bus.h>
#include<kernel/mm/numa.h>
#include<kernel/mm/mempolicy.h>
#include<kernel/soc/cpu.h>
#include<kernel/task/cpumask.h>
#include<kernel/task/sync.h>
#include<kernel/time/timer.h>
#include"numa-private.h"
#include"views-private.h"

enum numa_view_kind{
	NUMA_VIEW_STATE,
	NUMA_VIEW_CAPABILITIES,
	NUMA_VIEW_NODES,
	NUMA_VIEW_DISTANCES,
	NUMA_VIEW_NODE_STATE,
	NUMA_VIEW_NODE_STATISTICS,
	NUMA_VIEW_NODE_RANGES,
};

typedef struct numa_view_node{
	int nid;
	char path[32];
	kobject_bus*bus;
}numa_view_node;

typedef struct numa_sysfs_builder{
	numa_sysfs_view*views;
	size_t capacity;
	size_t count;
}numa_sysfs_builder;

static mutex view_lock=mutex_initiator("numa-views");
static kobject_bus*root_bus;
static numa_view_node*nodes;
static size_t node_count;
static numa_sysfs_view*sysfs_views;
static size_t sysfs_count;
static bool registered;

static const char*source_name(numa_source_t source){
	switch(source){
		case NUMA_SOURCE_OF:return "of";
		case NUMA_SOURCE_ACPI:return "acpi";
		default:return "uma";
	}
}

static int write_u64(ipcbus_writer*w,uint64_t value){
	if(value<=(uint64_t)INT64_MAX)return ipcbus_write_int(w,(int64_t)value);
	uint8_t bytes[8];
	for(unsigned i=0;i<8;i++)bytes[i]=(uint8_t)(value>>(i*8U));
	return ipcbus_write_blob(w,bytes,sizeof(bytes));
}

static void write_u64_key(ipcbus_writer*w,const char*key,uint64_t value){
	ipcbus_write_key(w,key);
	write_u64(w,value);
}

static void write_stat_key(ipcbus_writer*w,const char*key,const uint64_t*value){
	write_u64_key(w,key,__atomic_load_n(value,__ATOMIC_RELAXED));
}

static void write_cpu_array(ipcbus_writer*w,const char*key,const cpumask_t*cpus){
	ipcbus_write_key(w,key);
	ipcbus_write_array_begin(w);
	for(int cpu=cpumask_first(cpus);cpu>=0;
		cpu=cpumask_next(cpus,cpu))
		ipcbus_write_int(w,cpu);
	ipcbus_write_array_end(w);
}

static void write_mask_list(
	ipcbus_writer*w,const char*key,const nodemask_t*mask,int max_nid
){
	ipcbus_write_key(w,key);
	ipcbus_write_array_begin(w);
	for(int nid=0;nid<=max_nid;nid++)
		if(nodemask_test(mask,(unsigned)nid))ipcbus_write_int(w,nid);
	ipcbus_write_array_end(w);
}

static void write_state(ipcbus_writer*w,const numa_topology_t*t){
	ipcbus_write_map_begin(w);
	ipcbus_write_key(w,"enabled");ipcbus_write_bool(w,t->enabled);
	ipcbus_write_key(w,"source");ipcbus_write_string(w,source_name(t->source));
	write_u64_key(w,"generation",t->generation);
	write_mask_list(w,"possible",&t->possible,t->max_nid);
	write_mask_list(w,"online",&t->online,t->max_nid);
	write_mask_list(w,"has_cpu",&t->has_cpu,t->max_nid);
	write_mask_list(w,"has_memory",&t->has_memory,t->max_nid);
	ipcbus_write_map_end(w);
}

static void write_nodes(ipcbus_writer*w,const numa_topology_t*t){
	ipcbus_write_map_begin(w);
	write_u64_key(w,"generation",t->generation);
	ipcbus_write_key(w,"nodes");ipcbus_write_array_begin(w);
	for(int nid=0;nid<=t->max_nid;nid++)if(t->nodes[nid].possible){
		const numa_node_t*node=&t->nodes[nid];
		ipcbus_write_map_begin(w);
		ipcbus_write_key(w,"nid");ipcbus_write_int(w,nid);
		ipcbus_write_key(w,"online");ipcbus_write_bool(w,node->online);
		ipcbus_write_key(w,"has_cpu");ipcbus_write_bool(w,node->has_cpu);
		ipcbus_write_key(w,"has_memory");ipcbus_write_bool(w,node->has_memory);
		write_u64_key(w,"memory_bytes",node->managed_bytes);
		write_u64_key(w,"free_bytes",numa_node_free_bytes(nid));
		ipcbus_write_map_end(w);
	}
	ipcbus_write_array_end(w);
	ipcbus_write_map_end(w);
}

static void write_distances(ipcbus_writer*w,const numa_topology_t*t){
	size_t stride=(size_t)t->max_nid+1U;
	ipcbus_write_map_begin(w);
	write_u64_key(w,"generation",t->generation);
	ipcbus_write_key(w,"distances");ipcbus_write_array_begin(w);
	for(int from=0;from<=t->max_nid;from++)if(t->nodes[from].possible)
		for(int to=0;to<=t->max_nid;to++)if(t->nodes[to].possible){
			ipcbus_write_map_begin(w);
			ipcbus_write_key(w,"from");ipcbus_write_int(w,from);
			ipcbus_write_key(w,"to");ipcbus_write_int(w,to);
			ipcbus_write_key(w,"distance");
			ipcbus_write_int(w,t->distance[(size_t)from*stride+(size_t)to]);
			ipcbus_write_map_end(w);
		}
	ipcbus_write_array_end(w);
	ipcbus_write_map_end(w);
}

static void write_capabilities(ipcbus_writer*w){
	ipcbus_write_map_begin(w);
	ipcbus_write_key(w,"policy_modes");ipcbus_write_array_begin(w);
	FOREACH_INITDATA(INITDATA_MEMPOLICY_MODE,item){
		const mempolicy_mode_ops*ops=item.data->value;
		if(!ops)continue;
		ipcbus_write_map_begin(w);
		ipcbus_write_key(w,"mode");ipcbus_write_int(w,ops->mode);
		ipcbus_write_key(w,"name");ipcbus_write_string(w,ops->name);
		ipcbus_write_map_end(w);
	}
	ipcbus_write_array_end(w);
	ipcbus_write_key(w,"syscalls");ipcbus_write_array_begin(w);
	ipcbus_write_string(w,"set_mempolicy");
	ipcbus_write_string(w,"get_mempolicy");
	ipcbus_write_string(w,"mbind");
	ipcbus_write_string(w,"move_pages");
	ipcbus_write_string(w,"migrate_pages");
	ipcbus_write_array_end(w);
	ipcbus_write_key(w,"discovery_sources");ipcbus_write_array_begin(w);
	ipcbus_write_string(w,"of");
	ipcbus_write_string(w,"acpi_srat_slit");
	ipcbus_write_array_end(w);
	write_u64_key(w,"max_nodes",NUMA_MAX_NODES);
	write_u64_key(w,"mask_bits",NUMA_MAX_NODES);
	ipcbus_write_key(w,"move_all");ipcbus_write_bool(w,false);
	ipcbus_write_key(w,"unavailable");ipcbus_write_array_begin(w);
	ipcbus_write_string(w,"weighted_interleave");
	ipcbus_write_string(w,"automatic_balancing");
	ipcbus_write_string(w,"hmat");
	ipcbus_write_string(w,"memory_hot_remove");
	ipcbus_write_string(w,"set_mempolicy_home_node");
	ipcbus_write_string(w,"acpi_pxm");
	ipcbus_write_array_end(w);
	ipcbus_write_map_end(w);
}

static int node_read(ipcbus_writer*w,void*data,unsigned id){
	numa_view_node*node=data;
	numa_topology_t*t=numa_topology_get();
	if(!t)return ENODEV;
	const numa_node_t*at=&t->nodes[node->nid];
	int error=0;
	switch(id){
		case NUMA_VIEW_NODE_STATE:{
			ipcbus_write_map_begin(w);
			ipcbus_write_key(w,"nid");ipcbus_write_int(w,at->nid);
			ipcbus_write_key(w,"pxm");
			if(at->pxm==NUMA_NO_PXM)ipcbus_write_null(w);
			else write_u64(w,at->pxm);
			ipcbus_write_key(w,"online");ipcbus_write_bool(w,at->online);
			write_cpu_array(w,"cpus",&at->cpus);
			write_u64_key(w,"memory_bytes",at->managed_bytes);
			write_u64_key(w,"free_bytes",numa_node_free_bytes(at->nid));
			write_u64_key(w,"generation",t->generation);
			ipcbus_write_map_end(w);
			break;
		}
		case NUMA_VIEW_NODE_STATISTICS:{
			timespec now={0};
			timer_read_timespec(&now);
			uint64_t ns=(uint64_t)now.tv_sec*1000000000U+
				(uint64_t)now.tv_nsec;
			ipcbus_write_map_begin(w);
			write_u64_key(w,"sample_ns",ns);
			ipcbus_write_key(w,"pages");ipcbus_write_bool(w,true);
			write_stat_key(w,"numa_hit",&at->stats.alloc_hit);
			write_stat_key(w,"numa_miss",&at->stats.alloc_miss);
			write_stat_key(w,"numa_foreign",&at->stats.alloc_foreign);
			write_stat_key(w,"interleave_hit",&at->stats.interleave_hit);
			write_stat_key(w,"local_node",&at->stats.local_node);
			write_stat_key(w,"other_node",&at->stats.other_node);
			write_stat_key(w,"migration_attempted",
				&at->stats.migrate_attempted);
			write_stat_key(w,"migration_succeeded",
				&at->stats.migrate_succeeded);
			write_stat_key(w,"migration_failed",
				&at->stats.migrate_failed);
			ipcbus_write_map_end(w);
			break;
		}
		case NUMA_VIEW_NODE_RANGES:
			ipcbus_write_array_begin(w);
			for(size_t i=0;i<t->nr_ranges;i++){
				const numa_range_t*range=&t->ranges[i];
				if(range->nid!=node->nid)continue;
				ipcbus_write_map_begin(w);
				write_u64_key(w,"base",range->start);
				write_u64_key(w,"length",range->end-range->start);
				ipcbus_write_key(w,"kind");ipcbus_write_int(w,range->kind);
				ipcbus_write_key(w,"flags");ipcbus_write_int(w,range->flags);
				ipcbus_write_key(w,"nid");ipcbus_write_int(w,range->nid);
				ipcbus_write_map_end(w);
			}
			ipcbus_write_array_end(w);
			break;
		default:error=EINVAL;break;
	}
	numa_topology_put(t);
	return error?:w->error;
}

static int root_read(ipcbus_writer*w,void*data,unsigned id){
	(void)data;
	numa_topology_t*t=numa_topology_get();
	if(!t)return ENODEV;
	switch(id){
		case NUMA_VIEW_STATE:write_state(w,t);break;
		case NUMA_VIEW_CAPABILITIES:write_capabilities(w);break;
		case NUMA_VIEW_NODES:write_nodes(w,t);break;
		case NUMA_VIEW_DISTANCES:write_distances(w,t);break;
		default:numa_topology_put(t);return EINVAL;
	}
	numa_topology_put(t);
	return w->error;
}

static int snapshot(ipcbus_kcall*call,void*data){
	(void)data;
	numa_topology_t*t=numa_topology_get();
	if(!t)return -ENODEV;
	ipcbus_writer w;
	ipcbus_writer_init(&w,NULL,0);
	ipcbus_write_map_begin(&w);
	write_u64_key(&w,"generation",t->generation);
	ipcbus_write_key(&w,"state");write_state(&w,t);
	ipcbus_write_key(&w,"nodes");write_nodes(&w,t);
	ipcbus_write_key(&w,"distances");write_distances(&w,t);
	ipcbus_write_map_end(&w);
	int r=kobject_bus_reply(call,&w);
	ipcbus_writer_fini(&w);
	numa_topology_put(t);
	return r?r:0;
}

static bool request_u64(ipcbus_view request,const char*key,uint64_t*out){
	ipcbus_view value=ipcbus_view_get(request,key);
	int64_t number;
	if(!value.at)return false;
	if(!ipcbus_view_int(value,&number)||number<0)return true;
	*out=(uint64_t)number;
	return false;
}

static int list_page(ipcbus_kcall*call,void*data){
	(void)data;
	ipcbus_view request=ipcbus_kcall_request(call);
	if(request.at&&ipcbus_view_type(request)!=IPCBUS_TYPE_MAP)return -EINVAL;
	const char*kind="nodes";
	ipcbus_view value=ipcbus_view_get(request,"kind");
	if(value.at&&!(kind=ipcbus_view_string(value,NULL)))return -EINVAL;
	if(strcmp(kind,"nodes")&&strcmp(kind,"distances"))return -EINVAL;
	uint64_t generation=0,after=0,limit=IPCBUS_LIST_PAGE_MAX;
	if(request_u64(request,"generation",&generation)||
	   request_u64(request,"after",&after)||
	   request_u64(request,"limit",&limit))return -EINVAL;
	if(!limit)return -EINVAL;
	if(limit>IPCBUS_LIST_PAGE_MAX)limit=IPCBUS_LIST_PAGE_MAX;
	numa_topology_t*t=numa_topology_get();
	if(!t)return -ENODEV;
	if((generation&&generation!=t->generation)||after>SIZE_MAX){
		numa_topology_put(t);
		return -EAGAIN;
	}
	bool distances=!strcmp(kind,"distances");
	size_t total=0;
	if(distances){
		for(int from=0;from<=t->max_nid;from++)if(t->nodes[from].possible)
			for(int to=0;to<=t->max_nid;to++)if(t->nodes[to].possible)total++;
	}else total=t->nr_nodes;
	if(after>total){
		numa_topology_put(t);
		return -EAGAIN;
	}
	ipcbus_writer w;
	ipcbus_writer_init(&w,NULL,0);
	ipcbus_write_map_begin(&w);
	ipcbus_write_key(&w,"kind");ipcbus_write_string(&w,kind);
	write_u64_key(&w,"generation",t->generation);
	ipcbus_write_key(&w,"entries");ipcbus_write_array_begin(&w);
	size_t cursor=0,written=0;
	if(!distances){
		for(int nid=0;nid<=t->max_nid&&written<limit;nid++){
			if(!t->nodes[nid].possible)continue;
			if(cursor++<after)continue;
			ipcbus_write_map_begin(&w);
			ipcbus_write_key(&w,"nid");ipcbus_write_int(&w,nid);
			ipcbus_write_key(&w,"online");ipcbus_write_bool(&w,t->nodes[nid].online);
			ipcbus_write_key(&w,"has_cpu");ipcbus_write_bool(&w,t->nodes[nid].has_cpu);
			ipcbus_write_key(&w,"has_memory");
			ipcbus_write_bool(&w,t->nodes[nid].has_memory);
			ipcbus_write_map_end(&w);
			written++;
		}
	}else{
		size_t stride=(size_t)t->max_nid+1U;
		for(int from=0;from<=t->max_nid&&written<limit;from++){
			if(!t->nodes[from].possible)continue;
			for(int to=0;to<=t->max_nid&&written<limit;to++){
				if(!t->nodes[to].possible)continue;
				if(cursor++<after)continue;
				ipcbus_write_map_begin(&w);
				ipcbus_write_key(&w,"from");ipcbus_write_int(&w,from);
				ipcbus_write_key(&w,"to");ipcbus_write_int(&w,to);
				ipcbus_write_key(&w,"distance");ipcbus_write_int(&w,
					t->distance[(size_t)from*stride+(size_t)to]);
				ipcbus_write_map_end(&w);
				written++;
			}
		}
	}
	ipcbus_write_array_end(&w);
	ipcbus_write_key(&w,"next");
	if(cursor<total&&written){
		ipcbus_write_map_begin(&w);
		write_u64_key(&w,"generation",t->generation);
		write_u64_key(&w,"after",after+written);
		ipcbus_write_map_end(&w);
	}else ipcbus_write_null(&w);
	ipcbus_write_map_end(&w);
	int r=kobject_bus_reply(call,&w);
	ipcbus_writer_fini(&w);
	numa_topology_put(t);
	return r?r:0;
}

static int describe(ipcbus_kcall*call,void*data){
	(void)data;
	ipcbus_writer w;
	ipcbus_writer_init(&w,NULL,0);
	ipcbus_write_map_begin(&w);
	write_u64_key(&w,"version",1);
	ipcbus_write_key(&w,"root");ipcbus_write_array_begin(&w);
	ipcbus_write_string(&w,"State");
	ipcbus_write_string(&w,"Capabilities");
	ipcbus_write_string(&w,"Nodes");
	ipcbus_write_string(&w,"Distances");
	ipcbus_write_string(&w,"Changed");
	ipcbus_write_array_end(&w);
	ipcbus_write_key(&w,"node");ipcbus_write_array_begin(&w);
	ipcbus_write_string(&w,"State");
	ipcbus_write_string(&w,"Statistics");
	ipcbus_write_string(&w,"Ranges");
	ipcbus_write_string(&w,"Changed");
	ipcbus_write_array_end(&w);
	ipcbus_write_map_end(&w);
	int r=kobject_bus_reply(call,&w);
	ipcbus_writer_fini(&w);
	return r?r:0;
}

static int format_mask_list(void*context,char*buffer,size_t size){
	unsigned kind=(unsigned)(uintptr_t)context;
	numa_topology_t*t=numa_topology_get();
	if(!t)return -ENODEV;
	const nodemask_t*mask=&t->possible;
	if(kind==1)mask=&t->online;
	else if(kind==2)mask=&t->has_cpu;
	else if(kind==3||kind==4)mask=&t->has_memory;
	else if(kind==5)mask=&t->has_generic_initiator;
	size_t used=nodemask_format_list(mask,buffer,size);
	if(used+1<size)buffer[used++]='\n';
	if(used<size)buffer[used]=0;
	numa_topology_put(t);
	return (int)used;
}

static int format_cpulist(void*context,char*buffer,size_t size){
	int nid=(int)(intptr_t)context;
	cpumask_t cpus,online;
	numa_node_cpu_mask(nid,&cpus);
	numa_cpu_mask(&online);
	cpumask_and(&cpus,&cpus,&online);
	size_t used=cpumask_format_list(&cpus,buffer,size);
	if(used+1<size)buffer[used++]='\n';
	if(used<size)buffer[used]=0;
	return (int)used;
}

int numa_cpumap_format(
	const cpumask_t*cpus,unsigned width,char*buffer,size_t size
){
	size_t used=0;
	if(!cpus||!buffer||!width||width>CPUMASK_MAX_CPUS)return -EINVAL;
	const unsigned groups=(width+31U)/32U;
	const unsigned top_bits=width%32U?width%32U:32U;
	const unsigned top_digits=(top_bits+3U)/4U;
	for(unsigned group=groups;group;group--){
		uint32_t value=0;
		unsigned bits=group==groups?top_bits:32U;
		for(unsigned bit=0;bit<bits;bit++)if(cpumask_test(
			cpus,(group-1U)*32U+bit))value|=UINT32_C(1)<<bit;
		int written;
		if(group==groups)written=snprintf(buffer+used,size>used?size-used:0,
			"%0*x",top_digits,value);
		else written=snprintf(buffer+used,size>used?size-used:0,
			",%08x",value);
		if(written<0||(size_t)written>=size-used)return -EOVERFLOW;
		used+=(size_t)written;
	}
	if(used+2>size)return -EOVERFLOW;
	buffer[used++]='\n';
	buffer[used]=0;
	return (int)used;
}

static unsigned numa_possible_cpu_bits(void){
	unsigned width=0;
	for(unsigned cpu=0;cpu<CPU_MAX_COUNT;cpu++)
		if(cpus_virt_map[cpu])width=cpu+1U;
	return width?width:1U;
}

static int format_cpumap(void*context,char*buffer,size_t size){
	int nid=(int)(intptr_t)context;
	cpumask_t cpus,online;
	numa_node_cpu_mask(nid,&cpus);
	numa_cpu_mask(&online);
	cpumask_and(&cpus,&cpus,&online);
	return numa_cpumap_format(&cpus,numa_possible_cpu_bits(),buffer,size);
}

int numa_format_distance(int nid,char*buffer,size_t size){
	numa_topology_t*t=numa_topology_get();
	int used=0;
	size_t stride=t?(size_t)t->max_nid+1U:0;
	if(t)for(int to=nodemask_first(&t->online);to>=0;
		to=nodemask_next(&t->online,(unsigned)to)){
		int n=snprintf(buffer+used,size>(size_t)used?size-(size_t)used:0,
			used?" %u":"%u",t->distance[(size_t)nid*stride+(size_t)to]);
		if(n<0||(size_t)n>=size-(size_t)used){
			numa_topology_put(t);return -EOVERFLOW;
		}
		used+=n;
	}
	numa_topology_put(t);
	if((size_t)used+2>size)return -EOVERFLOW;
	buffer[used++]='\n';
	buffer[used]=0;
	return used;
}

static int format_distance(void*context,char*buffer,size_t size){
	return numa_format_distance((int)(intptr_t)context,buffer,size);
}

static int append_meminfo_line(
	char*buffer,size_t size,size_t*used,int nid,const char*name,
	uint64_t value
){
	int written=snprintf(buffer+*used,size>*used?size-*used:0,
		"Node %d %-16s%8llu kB\n",nid,name,(unsigned long long)value);
	if(written<0||written>=(int)(size-*used))return EOVERFLOW;
	*used+=(size_t)written;
	return 0;
}

static int format_meminfo(void*context,char*buffer,size_t size){
	int nid=(int)(intptr_t)context;
	numa_node_t node;
	if(numa_node_get(nid,&node))return -ENODEV;
	uint64_t total=node.managed_bytes/1024U;
	uint64_t free=numa_node_free_bytes(nid)/1024U;
	size_t used=0;
	static const char*names[]={
		"MemTotal:","MemFree:","MemUsed:","SwapCached:",
		"Active:","Inactive:","Active(anon):","Inactive(anon):",
		"Active(file):","Inactive(file):","Unevictable:","Mlocked:",
		"Dirty:","Writeback:","FilePages:","Mapped:","AnonPages:",
		"Shmem:","KernelStack:","PageTables:","SecPageTables:",
		"NFS_Unstable:","Bounce:","WritebackTmp:","KReclaimable:",
		"Slab:","SReclaimable:","SUnreclaim:","AnonHugePages:",
		"ShmemHugePages:","ShmemPmdMapped:","FileHugePages:",
		"FilePmdMapped:","Unaccepted:","Balloon:","GPUActive:",
		"GPUReclaim:",
	};
	for(size_t i=0;i<ARRAY_SIZE(names);i++){
		uint64_t value=0;
		if(i==0)value=total;
		else if(i==1)value=free;
		else if(i==2)value=total>free?total-free:0;
		if(append_meminfo_line(buffer,size,&used,nid,names[i],value))
			return -EOVERFLOW;
	}
	return (int)used;
}

int numa_format_numastat(int nid,char*buffer,size_t size){
	numa_node_t node;
	if(numa_node_get(nid,&node))return -ENODEV;
	int used=snprintf(buffer,size,
		"numa_hit %llu\nnuma_miss %llu\nnuma_foreign %llu\n"
		"interleave_hit %llu\nlocal_node %llu\nother_node %llu\n",
		(unsigned long long)node.stats.alloc_hit,
		(unsigned long long)node.stats.alloc_miss,
		(unsigned long long)node.stats.alloc_foreign,
		(unsigned long long)node.stats.interleave_hit,
		(unsigned long long)node.stats.local_node,
		(unsigned long long)node.stats.other_node);
	return used<0?-EINVAL:(size_t)used>=size?-EOVERFLOW:used;
}

static int format_numastat(void*context,char*buffer,size_t size){
	return numa_format_numastat((int)(intptr_t)context,buffer,size);
}

static int format_vmstat(void*context,char*buffer,size_t size){
	int nid=(int)(intptr_t)context;
	uint64_t free=numa_node_free_bytes(nid)/PAGE_SIZE;
	size_t used=0;
	static const char*zone_names[]={
		"nr_free_pages","nr_free_pages_blocks","nr_zone_inactive_anon",
		"nr_zone_active_anon","nr_zone_inactive_file","nr_zone_active_file",
		"nr_zone_unevictable","nr_zone_write_pending","nr_mlock",
		"nr_free_cma",
	};
	static const char*numa_names[]={
		"numa_hit","numa_miss","numa_foreign","numa_interleave",
		"numa_local","numa_other",
	};
	static const char*node_names[]={
		"nr_inactive_anon","nr_active_anon","nr_inactive_file",
		"nr_active_file","nr_unevictable","nr_slab_reclaimable",
		"nr_slab_unreclaimable","nr_isolated_anon","nr_isolated_file",
		"workingset_nodes","workingset_refault_anon","workingset_refault_file",
		"workingset_activate_anon","workingset_activate_file",
		"workingset_restore_anon","workingset_restore_file",
		"workingset_nodereclaim","nr_anon_pages","nr_mapped",
		"nr_file_pages","nr_dirty","nr_writeback","nr_shmem",
		"nr_shmem_hugepages","nr_shmem_pmdmapped","nr_file_hugepages",
		"nr_file_pmdmapped","nr_anon_transparent_hugepages",
		"nr_vmscan_write","nr_vmscan_immediate_reclaim","nr_dirtied",
		"nr_written","nr_throttled_written","nr_kernel_misc_reclaimable",
		"nr_foll_pin_acquired","nr_foll_pin_released","nr_vmalloc",
		"nr_kernel_stack","nr_shadow_call_stack","nr_page_table_pages",
		"nr_sec_page_table_pages","nr_iommu_pages","nr_swapcached",
		"pgpromote_success","pgpromote_candidate","pgpromote_candidate_nrl",
		"pgdemote_kswapd","pgdemote_direct","pgdemote_khugepaged",
		"pgdemote_proactive","pgsteal_kswapd","pgsteal_direct",
		"pgsteal_khugepaged","pgsteal_proactive","pgsteal_anon",
		"pgsteal_file","pgscan_kswapd","pgscan_direct",
		"pgscan_khugepaged","pgscan_proactive","pgscan_anon",
		"pgscan_file","pgrotate_anon","pgrotate_file","pgrefill",
		"nr_hugetlb","nr_balloon_pages","nr_kernel_file_pages",
		"nr_gpu_active","nr_gpu_reclaim",
	};
	for(size_t i=0;i<ARRAY_SIZE(zone_names);i++){
		uint64_t value=i==0?free:0;
		int written=snprintf(buffer+used,size>used?size-used:0,
			"%s %llu\n",zone_names[i],(unsigned long long)value);
		if(written<0||written>=(int)(size-used))return -EOVERFLOW;
		used+=(size_t)written;
	}
	numa_node_t node;
	if(numa_node_get(nid,&node))return -ENODEV;
	for(size_t i=0;i<ARRAY_SIZE(numa_names);i++){
		uint64_t value=0;
		if(i==0)value=node.stats.alloc_hit;
		else if(i==1)value=node.stats.alloc_miss;
		else if(i==2)value=node.stats.alloc_foreign;
		else if(i==3)value=node.stats.interleave_hit;
		else if(i==4)value=node.stats.local_node;
		else if(i==5)value=node.stats.other_node;
		int written=snprintf(buffer+used,size>used?size-used:0,
			"%s %llu\n",numa_names[i],(unsigned long long)value);
		if(written<0||written>=(int)(size-used))return -EOVERFLOW;
		used+=(size_t)written;
	}
	for(size_t i=0;i<ARRAY_SIZE(node_names);i++){
		int written=snprintf(buffer+used,size>used?size-used:0,
			"%s 0\n",node_names[i]);
		if(written<0||written>=(int)(size-used))return -EOVERFLOW;
		used+=(size_t)written;
	}
	return (int)used;
}

static int sysfs_read(
	void*context,uint64_t offset,void*buffer,size_t size,size_t*done
){
	numa_sysfs_view*view=context;
	int(*format)(void*,char*,size_t)=format_mask_list;
	switch(view->kind){
		case 0:case 1:case 2:case 3:case 4:case 5:format=format_mask_list;break;
		case 6:format=format_cpulist;break;
		case 7:format=format_cpumap;break;
		case 8:format=format_distance;break;
		case 9:format=format_meminfo;break;
		case 10:format=format_numastat;break;
		case 11:format=format_vmstat;break;
		default:return EINVAL;
	}
	void*arg=view->kind<=5?(void*)(uintptr_t)view->kind:
		(void*)(intptr_t)view->nid;
	if(!done)return EINVAL;
	*done=0;
	char*text=malloc(16384);
	if(!text)return ENOMEM;
	int r=format(arg,text,16384);
	if(r<0){
		free(text);
		return -r;
	}
	size_t length=(size_t)r;
	if(offset<length){
		size_t copy=MIN(size,length-(size_t)offset);
		memcpy(buffer,text+offset,copy);
		*done=copy;
	}
	free(text);
	return 0;
}

static int sysfs_add(
	numa_sysfs_builder*builder,unsigned kind,int nid,const char*path,
	const char*target
){
	if(!builder->views){
		builder->count++;
		return 0;
	}
	if(builder->count>=builder->capacity)return EOVERFLOW;
	numa_sysfs_view*view=&builder->views[builder->count];
	view->kind=kind;
	view->nid=nid;
	if(strlcpy(view->path,path,sizeof(view->path))>=sizeof(view->path))
		return ENAMETOOLONG;
	if(target&&strlcpy(view->target,target,sizeof(view->target))>=sizeof(view->target))
		return ENAMETOOLONG;
	view->attribute=(sysfs_attribute){
		.path=view->path,.mode=target?0777:0444,.context=view,
		.read=target?NULL:sysfs_read,
		.symlink_target=target?view->target:NULL,
	};
	builder->count++;
	return 0;
}

int numa_sysfs_build(
	const numa_topology_t*t,numa_sysfs_view*views,size_t capacity,size_t*count
){
	numa_sysfs_builder builder={.views=views,.capacity=capacity};
	static const char*names[]={
		"possible","online","has_cpu","has_memory","has_normal_memory",
		"has_generic_initiator",
	};
	int r=0;
	for(unsigned i=0;i<ARRAY_SIZE(names)&&!r;i++){
		char path[64];
		snprintf(path,sizeof(path),"/devices/system/node/%s",names[i]);
		r=sysfs_add(&builder,i,0,path,NULL);
	}
	for(size_t i=0;i<t->nr_nodes&&!r;i++){
		if(!t->nodes[i].online)continue;
		char base[64],path[128];
		int nid=t->nodes[i].nid;
		snprintf(base,sizeof(base),"/devices/system/node/node%d",nid);
		snprintf(path,sizeof(path),"%s/cpulist",base);
		if((r=sysfs_add(&builder,6,nid,path,NULL)))break;
		snprintf(path,sizeof(path),"%s/cpumap",base);
		if((r=sysfs_add(&builder,7,nid,path,NULL)))break;
		snprintf(path,sizeof(path),"%s/distance",base);
		if((r=sysfs_add(&builder,8,nid,path,NULL)))break;
		snprintf(path,sizeof(path),"%s/meminfo",base);
		if((r=sysfs_add(&builder,9,nid,path,NULL)))break;
		snprintf(path,sizeof(path),"%s/numastat",base);
		if((r=sysfs_add(&builder,10,nid,path,NULL)))break;
		snprintf(path,sizeof(path),"%s/vmstat",base);
		if((r=sysfs_add(&builder,11,nid,path,NULL)))break;
		for(unsigned cpu=0;cpu<CPUMASK_MAX_CPUS&&!r;cpu++){
			if(!cpumask_test(&t->nodes[i].cpus,cpu))continue;
			char target[64];
			snprintf(path,sizeof(path),"%s/cpu%u",base,cpu);
			snprintf(target,sizeof(target),"../../cpu/cpu%u",cpu);
			if((r=sysfs_add(&builder,11,nid,path,target)))break;
			snprintf(path,sizeof(path),"/devices/system/cpu/cpu%u/node%d",cpu,nid);
			snprintf(target,sizeof(target),"../../node/node%d",nid);
			r=sysfs_add(&builder,11,nid,path,target);
		}
	}
	*count=builder.count;
	return r;
}

static int register_sysfs(const numa_topology_t*t){
	size_t capacity=0,count=0;
	int r=numa_sysfs_build(t,NULL,0,&capacity);
	if(r)return r;
	sysfs_views=calloc(capacity,sizeof(*sysfs_views));
	if(!sysfs_views)return ENOMEM;
	r=numa_sysfs_build(t,sysfs_views,capacity,&count);
	if(r)return r;
	while(sysfs_count<count){
		r=sysfs_register_attribute(&sysfs_views[sysfs_count].attribute);
		if(r)break;
		sysfs_count++;
	}
	return r;
}

#define VIEW_PROP(_name,_type,_id) \
	{.name=(_name),.type=IPCBUS_TYPE_##_type,.id=(_id),.lazy=true,.get=root_read}
static const kobject_bus_property root_properties[]={
	VIEW_PROP("State",MAP,NUMA_VIEW_STATE),
	VIEW_PROP("Capabilities",MAP,NUMA_VIEW_CAPABILITIES),
	VIEW_PROP("Nodes",MAP,NUMA_VIEW_NODES),
	VIEW_PROP("Distances",MAP,NUMA_VIEW_DISTANCES),
};
#undef VIEW_PROP

#define NODE_PROP(_name,_type,_id,_mode) \
	{.name=(_name),.type=IPCBUS_TYPE_##_type,.id=(_id),.mode=(_mode),\
	 .lazy=true,.get=node_read}
static const kobject_bus_property node_properties[]={
	NODE_PROP("State",MAP,NUMA_VIEW_NODE_STATE,0),
	NODE_PROP("Statistics",MAP,NUMA_VIEW_NODE_STATISTICS,0),
	NODE_PROP("Ranges",ARRAY,NUMA_VIEW_NODE_RANGES,0400),
};
#undef NODE_PROP

static const kobject_bus_method root_methods[]={
	{.name="Snapshot",.call=snapshot,.mode=0555,.group=0},
	{.name="ListPage",.call=list_page,.mode=0555,.group=0},
	{.name="Describe",.call=describe,.mode=0555,.group=0},
};
static const kobject_bus_desc root_desc={
	.properties=root_properties,.nproperties=ARRAY_SIZE(root_properties),
	.methods=root_methods,.nmethods=ARRAY_SIZE(root_methods),
};
static const kobject_bus_desc node_desc={
	.properties=node_properties,.nproperties=ARRAY_SIZE(node_properties),
};

static void views_unregister(void){
	while(sysfs_count)
		(void)sysfs_unregister_attribute(&sysfs_views[--sysfs_count].attribute);
	free(sysfs_views);
	sysfs_views=NULL;
	for(size_t i=0;i<node_count;i++)kobject_bus_unregister(nodes[i].bus);
	free(nodes);
	nodes=NULL;
	node_count=0;
	kobject_bus_unregister(root_bus);
	root_bus=NULL;
}

static int prepare(void){
	mutex_lock_uninterruptible(&view_lock);
	if(registered){
		mutex_unlock(&view_lock);
		return 0;
	}
	numa_topology_t*t=numa_topology_get();
	if(!t){
		mutex_unlock(&view_lock);
		return EAGAIN;
	}
	int r=kobject_bus_register("/kernel/numa",&root_desc,NULL,&root_bus);
	if(!r&&t->nr_nodes){
		nodes=calloc(t->nr_nodes,sizeof(*nodes));
		if(!nodes)r=ENOMEM;
	}
	for(size_t i=0;i<t->nr_nodes&&!r;i++){
		nodes[i].nid=t->nodes[i].nid;
		snprintf(nodes[i].path,sizeof(nodes[i].path),"/kernel/numa/node%d",
			nodes[i].nid);
		r=kobject_bus_register(nodes[i].path,&node_desc,&nodes[i],&nodes[i].bus);
		if(!r)node_count++;
	}
	if(!r)r=register_sysfs(t);
	if(r)views_unregister();
	else registered=true;
	numa_topology_put(t);
	mutex_unlock(&view_lock);
	if(r)log_error("publish NUMA views failed: %s",strerror(r));
	return r;
}

static void numa_views_init(void){
	int r=prepare();
	if(r)log_warn("NUMA views unavailable: %s",strerror(r));
}

REGISTER_IPCBUS_NAMESPACE(numa,"/kernel/numa",prepare);
REGISTER_TASK_INIT(numa_views_init);
