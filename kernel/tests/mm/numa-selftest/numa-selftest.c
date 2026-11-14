/* SPDX-License-Identifier: LGPL-3.0-or-later */

#include"../mm-selftest/mm-selftest-private.h"
#include<kernel/mm/nodemask.h>
#include<kernel/task/cpumask.h>
#include<kernel/mm/numa.h>
#include<kernel/soc/cpu.h>
#include<kernel/fs/filesystem.h>
#include<stdio.h>
#include<libfdt.h>
#include<kernel/core/fdt.h>
#include<kernel/core/of.h>
#include"../../../mm/numa/numa-private.h"
#include"../../../mm/numa/views-private.h"
#include"../../../mm/numa/discovery/numa-source-private.h"
#include"../../../mm/numa/tables/numa-table-private.h"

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
	nodemask_set(&nodes,4);
	nodemask_set(&nodes,200);
	check(nodemask_weight(&nodes)==4,"node mask weight counts sparse bits");
	check(nodemask_first(&nodes)==1&&nodemask_next(&nodes,1)==3,
		"node mask iteration is ordered");
	check(nodemask_format_list(&nodes,text,sizeof(text))==9&&
		!strcmp(text,"1,3-4,200"),"node list formatting compresses ranges");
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
	cpumask_zero(&cpus);
	cpumask_set(&cpus,0),cpumask_set(&cpus,2);
	check(numa_cpumap_format(&cpus,4,text,sizeof(text))>0&&
		!strcmp(text,"5\n"),"cpumap trims a four-CPU top group");
	cpumask_set(&cpus,4);
	check(numa_cpumap_format(&cpus,5,text,sizeof(text))>0&&
		!strcmp(text,"15\n"),"cpumap pads a partial five-CPU top group");
	cpumask_zero(&cpus);
	cpumask_set(&cpus,0),cpumask_set(&cpus,2);
	cpumask_set(&cpus,32),cpumask_set(&cpus,34);
	check(numa_cpumap_format(&cpus,35,text,sizeof(text))>0&&
		!strcmp(text,"5,00000005\n"),"cpumap formats a partial group above 32 CPUs");
}

static bool sysfs_guard(const numa_sysfs_view*view){
	const unsigned char*bytes=(const unsigned char*)view;
	for(size_t i=0;i<sizeof(*view);i++)if(bytes[i]!=0xa5)return false;
	return true;
}

static void test_sysfs_views(void){
	numa_node_t nodes[2]={{.nid=0,.possible=true,.online=true},{.nid=1,.possible=true}};
	numa_topology_t topology={.nr_nodes=1,.nodes=nodes};
	for(unsigned cpu=0;cpu<64;cpu++)cpumask_set(&nodes[0].cpus,cpu);
	for(unsigned cpu=0;cpu<3;cpu++)cpumask_set(&topology.online_cpus,cpu);
	size_t capacity=0,count=0;
	check(!numa_sysfs_build(&topology,NULL,0,&capacity)&&capacity==140,
		"NUMA sysfs counts 64 discovered CPUs with only three online");
	numa_sysfs_view*views=calloc(capacity+1,sizeof(*views));
	check(views!=NULL,"allocate guarded NUMA sysfs views");
	if(!views)return;
	memset(&views[capacity],0xa5,sizeof(*views));
	int error=numa_sysfs_build(&topology,views,capacity,&count);
	check(!error&&count==140,"NUMA sysfs fills the counted capacity");
	check(sysfs_guard(&views[capacity]),"NUMA sysfs preserves its trailing guard");
	bool paths=!error&&count==140;
	for(unsigned cpu=0;cpu<64&&paths;cpu++){
		char path[128];
		size_t index=12U+cpu*2U;
		snprintf(path,sizeof(path),"/devices/system/node/node0/cpu%u",cpu);
		paths=!strcmp(views[index].path,path)&&
			views[index].attribute.context==&views[index]&&
			views[index].attribute.symlink_target!=NULL;
		snprintf(path,sizeof(path),"../../cpu/cpu%u",cpu);
		paths=paths&&!strcmp(views[index].attribute.symlink_target,path);
		snprintf(path,sizeof(path),"/devices/system/cpu/cpu%u/node0",cpu);
		paths=paths&&!strcmp(views[index+1].path,path)&&
			views[index+1].attribute.context==&views[index+1];
		if(paths){
			snprintf(path,sizeof(path),"../../node/node0");
			paths=!strcmp(views[index+1].attribute.symlink_target,path);
		}
	}
	check(paths,"NUMA sysfs lists both CPU links, including offline and failed CPUs");
	memset(&views[capacity-1],0xa5,sizeof(*views));
	check(numa_sysfs_build(&topology,views,capacity-1,&count)==EOVERFLOW&&
		count==capacity-1,"NUMA sysfs rejects a short destination");
	check(sysfs_guard(&views[capacity-1])&&sysfs_guard(&views[capacity]),
		"NUMA sysfs checks capacity before writing an entry");
	free(views);
	/* A failed CPU still belongs to its discovered node. */
	cpumask_clear(&nodes[0].cpus,63);
	cpumask_set(&nodes[1].cpus,63);
	cpumask_set(&nodes[1].cpus,CPUMASK_MAX_CPUS-1);
	topology.nr_nodes=2;
	nodes[1].online=true;
	check(!numa_sysfs_build(&topology,NULL,0,&capacity)&&capacity==148,
		"NUMA sysfs counts CPU-only nodes with no online CPUs");
	views=calloc(capacity+1,sizeof(*views));
	check(views!=NULL,"allocate multiple NUMA node views");
	if(!views)return;
	memset(&views[capacity],0xa5,sizeof(*views));
	error=numa_sysfs_build(&topology,views,capacity,&count);
	check(!error&&count==148&&sysfs_guard(&views[capacity]),
		"NUMA sysfs builds sparse CPU links across nodes without overflow");
	if(!error&&count==148){
		check(!strcmp(views[count-3].path,"/devices/system/cpu/cpu63/node1")&&
			!strcmp(views[count-1].path,"/devices/system/cpu/cpu255/node1"),
			"NUMA sysfs keeps failed and high CPU IDs on their discovered node");
	}
	free(views);
}

static void test_sysfs_mask_grammar(void){
	static const unsigned node_ids[]={0,2,3,5};
	numa_builder_t*builder=numa_builder_begin(NUMA_SOURCE_OF,true);
	numa_topology_t*topology=NULL,*old=NULL;
	file*fo=NULL;
	static char text[4096];
	memset(text,0,sizeof(text));
	size_t done=0;
	check(builder!=NULL,"start a sparse sysfs node-list fixture");
	if(!builder)return;
	for(size_t index=0;index<ARRAY_SIZE(node_ids);index++)
		check(!numa_builder_cpu(builder,64+index,node_ids[index],index%2==0),
			"add a possible offline node to the sysfs fixture");
	topology=numa_builder_finish(&builder);
	check(topology&&numa_possible_nodes()>=1,
		"build a sparse topology for sysfs node-list formatting");
	if(topology){
		cpumask_set(&topology->nodes[0].cpus,0);
		cpumask_set(&topology->nodes[3].cpus,1);
		numa_sysfs_view*views=NULL;
		size_t capacity=0,count=0;
		check(!numa_sysfs_build(topology,NULL,0,&capacity)&&capacity==22,
			"NUMA sysfs skips holes in sparse node IDs");
		views=calloc(capacity,sizeof(*views));
		if(views){
			bool sparse=true,seen0=false,seen3=false;
			check(!numa_sysfs_build(topology,views,capacity,&count)&&count==capacity,
				"NUMA sysfs builds only online sparse nodes");
			for(size_t i=0;i<count;i++){
				if(strstr(views[i].path,"/node2/")||strstr(views[i].path,"/node5/"))
					sparse=false;
				if(strstr(views[i].path,"/node0/"))seen0=true;
				if(strstr(views[i].path,"/node3/"))seen3=true;
			}
			check(sparse&&seen0&&seen3,
				"NUMA sysfs omits impossible node directories");
			free(views);
		}
		cpumask_set(&topology->nodes[0].cpus,0);
		cpumask_set(&topology->nodes[0].cpus,1);
		cpumask_set(&topology->nodes[0].cpus,2);
		cpumask_set(&topology->nodes[0].cpus,3);
		cpumask_set(&topology->online_cpus,0);
		cpumask_set(&topology->online_cpus,2);
		old=numa_topology_get();
		check(!numa_replace_topology(topology),
			"publish the sparse topology while reading sysfs");
		check(!file_open(NULL,&fo,"/sys/devices/system/node/possible",FILE_READ)&&
			!file_read(fo,text,sizeof(text)-1,&done)&&
			!strcmp(text,"0,2-3,5\n"),
			"sysfs possible uses Linux nodemask range compression");
		if(fo)file_unref(fo),fo=NULL;
		memset(text,0,sizeof(text)),done=0;
		check(!file_open(NULL,&fo,"/sys/devices/system/node/node0/cpulist",FILE_READ)&&
			!file_read(fo,text,sizeof(text)-1,&done)&&
			!strcmp(text,"0,2\n"),
			"node cpulist intersects discovered CPUs with online CPUs");
		if(fo)file_unref(fo),fo=NULL;
		memset(text,0,sizeof(text)),done=0;
		{
			cpumask_t expected_mask;
			char expected[128];
			unsigned width=0;
			cpumask_zero(&expected_mask);
			cpumask_set(&expected_mask,0),cpumask_set(&expected_mask,2);
			for(unsigned cpu=0;cpu<CPU_MAX_COUNT;cpu++)
				if(cpus_virt_map[cpu])width=cpu+1U;
			if(!width)width=1;
			check(!file_open(NULL,&fo,"/sys/devices/system/node/node0/cpumap",FILE_READ)&&
				!file_read(fo,text,sizeof(text)-1,&done)&&
				numa_cpumap_format(&expected_mask,width,expected,sizeof(expected))>0&&
				!strcmp(text,expected),
				"node cpumap uses Linux runtime width and online CPUs");
			check(numa_format_distance(0,text,2)==-EOVERFLOW,
				"node distance rejects a truncated snprintf result");
			check(numa_format_numastat(0,text,2)==-EOVERFLOW,
				"node numastat rejects a truncated snprintf result");
		}
		if(fo)file_unref(fo),fo=NULL;
		memset(text,0,sizeof(text)),done=0;
		check(!file_open(NULL,&fo,"/sys/devices/system/node/node0/meminfo",FILE_READ)&&
			!file_read(fo,text,sizeof(text)-1,&done)&&
			strstr(text,"Node 0 MemTotal:       ")&&
			strstr(text,"Node 0 Active(anon):   "),
			"node meminfo uses the Linux field set and padding");
		if(fo)file_unref(fo),fo=NULL;
		memset(text,0,sizeof(text)),done=0;
		check(!file_open(NULL,&fo,"/sys/devices/system/node/node0/vmstat",FILE_READ)&&
			!file_read(fo,text,sizeof(text)-1,&done)&&
			!strncmp(text,"nr_free_pages ",14)&&
			strstr(text,"numa_hit ")&&strstr(text,"nr_inactive_anon "),
			"node vmstat uses Linux zone, NUMA and node counters");
		if(fo)file_unref(fo),fo=NULL;
		if(old)check(!numa_replace_topology(old),
			"restore the system topology after sysfs mask testing");
	}
	if(fo)file_unref(fo);
	numa_topology_put(topology);
	numa_topology_put(old);
	numa_builder_abort(builder);
}

static void test_uma(void){
	uint64_t storage[32];
	numa_topology_t*old=numa_topology_get();
	numa_topology_t*topology=numa_topology_uma();
	fdt tree=(fdt)storage;
	check(topology&&!topology->enabled,"UMA topology is present and disabled");
	check(topology&&topology->max_nid==0&&topology->nodes[0].has_memory,
		"UMA places usable RAM on node zero");
	check(topology&&topology->distance[0]==NUMA_DIST_LOCAL,"UMA diagonal is local");
	check(topology&&!topology->nodes[0].unaffiliated_bytes,
		"UMA memory has an explicit node zero assignment");
	int replace=numa_replace_topology(topology);
	check(topology&&!replace,"publish the UMA topology for locality lookup");
	if(!topology||replace)goto out;
	if(fdt_create_empty_tree(tree,sizeof(storage))){
		check(false,"create a tree with a stale NUMA association");
		goto out;
	}
	int node=fdt_add_subnode(tree,0,"device");
	if(node<0||fdt_setprop_u32(tree,node,"numa-node-id",0)){
		check(false,"add a NUMA association to the disabled UMA tree");
		goto out;
	}
	check(numa_of_node_nid(tree,node)==NUMA_NO_NODE,
		"disabled UMA topology skips FDT locality traversal");
	if(old)check(!numa_replace_topology(old),
		"restore the previous topology after UMA lookup tests");
out:
	numa_topology_put(topology);
	if(old)numa_topology_put(old);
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
	numa_topology_t*topology=numa_builder_finish(&builder);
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
	check(!numa_builder_finish(&builder),"overlapping different-node affinity is rejected");
	check(!builder,"a rejected builder is cleared");
	builder=numa_builder_begin(NUMA_SOURCE_OF,true);
	if(!builder)return;
	numa_builder_memory(builder,0,base,base+PAGE_SIZE,NUMA_RANGE_AFFINITY);
	numa_builder_cpu(builder,9,1,true);
	numa_builder_distance(builder,0,1,NUMA_DIST_LOCAL);
	numa_topology_t*topology=numa_builder_finish(&builder);
	check(topology&&topology->distance[0*2U+1]==NUMA_DIST_REMOTE,
		"invalid distance falls back without losing memory");
	numa_topology_put(topology);
}

static int fixture_memory(
	fdt tree,const char*name,uint32_t nid,uint64_t base,uint64_t size
){
	fdt32_t reg[]={
		cpu_to_fdt32((uint32_t)(base>>32)),cpu_to_fdt32((uint32_t)base),
		cpu_to_fdt32((uint32_t)(size>>32)),cpu_to_fdt32((uint32_t)size),
	};
	int node=fdt_add_subnode(tree,of_path_offset(tree,"/"),name);
	if(node<0||fdt_setprop_string(tree,node,"device_type","memory")<0||
		fdt_setprop_u32(tree,node,"numa-node-id",nid)<0||
		fdt_setprop(tree,node,"reg",reg,sizeof(reg))<0)return -1;
	return node;
}

static int fixture_cpu(fdt tree,const char*name,uint32_t nid,uint32_t id){
	int cpus=of_path_offset(tree,"/cpus");
	if(cpus<0)return -1;
	int node=fdt_add_subnode(tree,cpus,name);
	if(node<0||fdt_setprop_string(tree,node,"device_type","cpu")<0||
		fdt_setprop_u32(tree,node,"numa-node-id",nid)<0||
		fdt_setprop_u32(tree,node,"reg",id)<0)return -1;
	return node;
}

static bool fixture_distance(fdt tree,const fdt32_t*matrix,size_t bytes){
	int node=fdt_add_subnode(tree,of_path_offset(tree,"/"),"distance-map");
	return node>=0&&fdt_setprop_string(
		tree,node,"compatible","numa-distance-map-v1"
	)>=0&&fdt_setprop(tree,node,"distance-matrix",matrix,(int)bytes)>=0;
}

static bool fixture_start(fdt storage,size_t bytes){
	int error=fdt_create_empty_tree(storage,bytes);
	if(error<0){log_error("fdt create failed: %d",error);return false;}
	int root=of_path_offset(storage,"/");
	int a=fdt_setprop_u32(storage,root,"#address-cells",2);
	int b=fdt_setprop_u32(storage,root,"#size-cells",2);
	int cpus=fdt_add_subnode(storage,root,"cpus");
	if(root<0||cpus<0){log_error("fdt nodes failed: %d/%d",root,cpus);return false;}
	int c=fdt_setprop_u32(storage,cpus,"#address-cells",1);
	int d=fdt_setprop_u32(storage,cpus,"#size-cells",0);
	if(a<0||b<0||c<0||d<0){
		log_error("fdt cells failed: %d/%d/%d/%d",a,b,c,d);
		return false;
	}
	return true;
}

static void put_u32(void*p,uint32_t value){
	memcpy(p,&value,sizeof(value));
}

static void put_u64(void*p,uint64_t value){
	memcpy(p,&value,sizeof(value));
}

static uint8_t*acpi_fixture(const char signature[4],size_t size){
	uint8_t*table=zalloc(size);
	if(!table)return NULL;
	memcpy(table,signature,4);
	put_u32(table+4,(uint32_t)size);
	return table;
}

static size_t srat_memory_entry(
	uint8_t*table,size_t offset,uint32_t pxm,uint64_t base,uint64_t size,
	uint32_t flags
){
	uint8_t*entry=table+offset;
	entry[0]=1,entry[1]=40;
	put_u32(entry+2,pxm);
	put_u64(entry+8,base);
	put_u64(entry+16,size);
	put_u32(entry+28,flags);
	return offset+40;
}

static size_t srat_gicc_entry(
	uint8_t*table,size_t offset,uint32_t pxm,uint32_t uid,uint32_t flags
){
	uint8_t*entry=table+offset;
	entry[0]=3,entry[1]=18;
	put_u32(entry+2,pxm);
	put_u32(entry+6,uid);
	put_u32(entry+10,flags);
	return offset+18;
}

static size_t srat_rintc_entry(
	uint8_t*table,size_t offset,uint32_t pxm,uint32_t uid,uint32_t flags
){
	uint8_t*entry=table+offset;
	entry[0]=7,entry[1]=20;
	put_u32(entry+4,pxm);
	put_u32(entry+8,uid);
	put_u32(entry+12,flags);
	return offset+20;
}

static size_t srat_generic_entry(
	uint8_t*table,size_t offset,uint32_t pxm,uint16_t segment,uint16_t bdf
){
	uint8_t*entry=table+offset;
	entry[0]=5,entry[1]=32,entry[3]=1;
	put_u32(entry+4,pxm);
	memcpy(entry+8,&segment,sizeof(segment));
	memcpy(entry+10,&bdf,sizeof(bdf));
	put_u32(entry+24,1);
	return offset+32;
}

static void test_acpi_discovery(void){
	size_t srat_size=48+2*40+18+20;
	uint8_t*srat=acpi_fixture("SRAT",srat_size);
	uint8_t*slit=acpi_fixture("SLIT",48);
	numa_acpi_cpu_id_t ids[]={{.uid=4,.firmware_id=0x100},{.uid=5,.firmware_id=0x200}};
	numa_builder_t*builder=numa_builder_begin(NUMA_SOURCE_ACPI,true);
	check(srat&&slit&&builder,"allocate ACPI topology fixtures");
	if(!srat||!slit||!builder)goto out;
	size_t offset=srat_memory_entry(srat,48,1,0x20000000,0x08000000,1);
	offset=srat_memory_entry(srat,offset,0,0x10000000,0x08000000,1);
	offset=srat_gicc_entry(srat,offset,0,4,1);
	offset=srat_rintc_entry(srat,offset,1,5,1);
	check(offset==srat_size,"build complete SRAT entries");
	put_u64(slit+36,2);
	slit[44]=10,slit[45]=40,slit[46]=20,slit[47]=10;
	check(!numa_srat_parse(srat,srat_size,ids,ARRAYLEN(ids),builder),
		"parse SRAT memory and processor affinities");
	check(builder->nr_memory==2&&builder->nr_cpu==2,
		"SRAT retains all memory and CPU entries");
	check(builder->cpu[0].firmware_id==0x100&&builder->cpu[1].firmware_id==0x200,
		"MADT UIDs map to firmware CPU identities");
	check(!numa_slit_parse(slit,48,builder),"parse a valid SLIT");
	check(builder->nr_distance==2,"SLIT retains directed off-diagonal entries");
	check(builder->distance[0].from==0&&builder->distance[0].to==1&&
		builder->distance[0].distance==40,"SLIT preserves asymmetry");
	numa_builder_abort(builder);
	builder=NULL;
	free(srat);
	free(slit);

	srat_size=48+4*40;
	srat=acpi_fixture("SRAT",srat_size);
	builder=numa_builder_begin(NUMA_SOURCE_ACPI,true);
	check(srat&&builder,"allocate a four-node SRAT fixture");
	if(!srat||!builder)goto out;
	offset=48;
	for(uint32_t node=0;node<4;node++)offset=srat_memory_entry(
		srat,offset,node,0x10000000+node*0x10000000U,0x08000000,1
	);
	check(!numa_srat_parse(srat,srat_size,NULL,0,builder)&&
		builder->nr_memory==4,"parse four-node SRAT ownership");
	numa_builder_abort(builder);
	builder=NULL;
	free(srat);

	srat=acpi_fixture("SRAT",88);
	builder=numa_builder_begin(NUMA_SOURCE_ACPI,true);
	check(srat&&builder,"allocate a disabled-affinity fixture");
	if(!srat||!builder)goto out;
	srat[48]=1,srat[49]=40;
	put_u32(srat+48+28,0);
	put_u32(srat+48+16,0x1000);
	check(!numa_srat_parse(srat,88,NULL,0,builder),
		"a disabled SRAT memory entry is valid");
	check(builder->nr_memory==0,"disabled memory affinities are ignored");
	numa_builder_abort(builder);
	builder=NULL;
	free(srat);

	for(uint32_t flags=2;flags<=4;flags<<=1){
		srat=acpi_fixture("SRAT",88);
		builder=numa_builder_begin(NUMA_SOURCE_ACPI,true);
		check(srat&&builder,"allocate a special-memory SRAT fixture");
		if(!srat||!builder)goto out;
		srat_memory_entry(srat,48,0,0x10000000,0x08000000,1|flags);
		check(!numa_srat_parse(srat,88,NULL,0,builder)&&
			builder->nr_memory==1&&builder->memory[0].kind==
			(flags==2?NUMA_RANGE_HOTPLUG:NUMA_RANGE_NONVOLATILE),
			"SRAT preserves hotplug and nonvolatile memory kinds");
		numa_builder_abort(builder);
		builder=NULL;
		free(srat);
		srat=NULL;
	}

	srat=acpi_fixture("SRAT",64);
	builder=numa_builder_begin(NUMA_SOURCE_ACPI,true);
	check(srat&&builder,"allocate a malformed SRAT fixture");
	if(!srat||!builder)goto out;
	srat[48]=1,srat[49]=40;
	check(numa_srat_parse(srat,64,NULL,0,builder)==EINVAL,
		"subtable lengths cannot escape the SRAT");
	numa_builder_abort(builder);
	builder=NULL;
	free(srat);
	srat = NULL;

	slit=acpi_fixture("SLIT",48);
	builder=numa_builder_begin(NUMA_SOURCE_ACPI,true);
	check(slit&&builder,"allocate an invalid-SLIT fixture");
	if(!slit||!builder)goto out;
	put_u64(slit+36,2);
	slit[44]=20,slit[45]=40,slit[46]=20,slit[47]=10;
	check(!numa_slit_parse(slit,48,builder)&&builder->nr_distance==0,
		"an invalid SLIT is discarded without topology loss");
	numa_builder_abort(builder);
	builder=NULL;
	put_u64(slit+36,NUMA_MAX_NODES+1U);
	builder=numa_builder_begin(NUMA_SOURCE_ACPI,true);
	check(builder&&!numa_slit_parse(slit,48,builder)&&
		builder->nr_distance==0,"an oversized SLIT uses distance fallback");
	numa_builder_abort(builder);
	builder=NULL;
out:
	numa_builder_abort(builder);
	free(srat);
	free(slit);
}

static void test_node_id_bounds(void){
	size_t storage_size=8192,srat_size=48+2*40;
	fdt tree=zalloc(storage_size);
	uint8_t*srat=acpi_fixture("SRAT",srat_size);
	uint8_t*slit=NULL;
	numa_builder_t*builder=NULL;
	numa_topology_t*topology=NULL;
	size_t slit_size=44+(size_t)NUMA_MAX_NODES*NUMA_MAX_NODES;
	check(tree&&srat,"allocate node-id bound fixtures");
	if(!tree||!srat)goto out;
	check(fixture_start(tree,storage_size),"create a highest-node DT fixture");
	check(fixture_memory(tree,"memory@10000000",NUMA_MAX_NODES-1U,
		0x10000000,0x08000000)>=0&&
		fixture_cpu(tree,"cpu@0",0,0)>=0,
		"add the highest valid device-tree node id");
	check(!numa_of_discover_tree(tree,&builder),"discover the highest valid DT id");
	topology=numa_builder_finish(&builder);
	check(topology&&topology->nr_nodes==NUMA_MAX_NODES&&
		topology->max_nid==(int)NUMA_MAX_NODES-1&&
		nodemask_test(&topology->possible,NUMA_MAX_NODES-1U),
		"the highest valid DT node id survives topology construction");
	numa_topology_put(topology);
	topology=NULL;

	check(fixture_start(tree,storage_size),"create an out-of-range DT fixture");
	check(fixture_memory(tree,"memory@10000000",NUMA_MAX_NODES,
		0x10000000,0x08000000)>=0,
		"add a device-tree node id one past the limit");
	check(numa_of_discover_tree(tree,&builder)==EINVAL&&!builder,
		"a device-tree node id past the limit is rejected");

	srat_memory_entry(srat,48,NUMA_MAX_NODES-1U,0x10000000,0x08000000,1);
	srat_memory_entry(srat,88,NUMA_MAX_NODES,0x20000000,0x08000000,1);
	builder=numa_builder_begin(NUMA_SOURCE_ACPI,true);
	check(builder&&!numa_srat_parse(srat,srat_size,NULL,0,builder)&&
		builder->nr_memory==2,
		"SRAT accepts sparse firmware node ids at the node-id limit");
	topology=numa_builder_finish(&builder);
	check(topology&&topology->nr_nodes==2&&topology->max_nid==1&&
		topology->nodes[0].pxm==NUMA_MAX_NODES-1U&&
		topology->nodes[1].pxm==NUMA_MAX_NODES,
		"sparse SRAT firmware ids compact into kernel node ids");
	numa_topology_put(topology);
	topology=NULL;

	slit=zalloc(slit_size);
	check(slit!=NULL,"allocate a full-size SLIT fixture");
	if(slit){
		memcpy(slit,"SLIT",4);
		put_u32(slit+4,(uint32_t)slit_size);
		put_u64(slit+36,NUMA_MAX_NODES);
		for(unsigned from=0;from<NUMA_MAX_NODES;from++)
			for(unsigned to=0;to<NUMA_MAX_NODES;to++)
				slit[44+(size_t)from*NUMA_MAX_NODES+to]=
					from==to?NUMA_DIST_LOCAL:20;
		free(srat);
		srat=acpi_fixture("SRAT",srat_size);
		check(srat!=NULL,"reallocate the SLIT SRAT fixture");
		if(!srat)goto out;
		srat_memory_entry(srat,48,0,0x10000000,0x08000000,1);
		srat_memory_entry(srat,88,NUMA_MAX_NODES-1U,0x20000000,0x08000000,1);
		builder=numa_builder_begin(NUMA_SOURCE_ACPI,true);
		check(builder&&!numa_srat_parse(srat,srat_size,NULL,0,builder)&&
			!numa_slit_parse(slit,slit_size,builder)&&
			builder->nr_distance==2,
			"a SLIT with the maximum node count is accepted");
		numa_builder_abort(builder);
		builder=NULL;
		free(slit);
		slit=NULL;
	}

	slit_size=44+(size_t)(NUMA_MAX_NODES+1U)*(NUMA_MAX_NODES+1U);
	slit=zalloc(slit_size);
	check(slit!=NULL,"allocate an oversized SLIT fixture");
	if(slit){
		memcpy(slit,"SLIT",4);
		put_u32(slit+4,(uint32_t)slit_size);
		put_u64(slit+36,NUMA_MAX_NODES+1U);
		for(unsigned from=0;from<=NUMA_MAX_NODES;from++)
			for(unsigned to=0;to<=NUMA_MAX_NODES;to++)
				slit[44+(size_t)from*(NUMA_MAX_NODES+1U)+to]=
					from==to?NUMA_DIST_LOCAL:20;
		builder=numa_builder_begin(NUMA_SOURCE_ACPI,true);
		check(builder&&!numa_slit_parse(slit,slit_size,builder)&&
			builder->nr_distance==0,
			"a SLIT with one node too many falls back to defaults");
		numa_builder_abort(builder);
		builder=NULL;
		free(slit);
		slit=NULL;
	}
out:
	numa_builder_abort(builder);
	numa_topology_put(topology);
	free(srat);
	free(slit);
	free(tree);
}

static void test_of_discovery(void){
	size_t storage_size=8192;
	fdt tree=zalloc(storage_size);
	numa_builder_t*builder=NULL;
	const fdt32_t distance[]={
		cpu_to_fdt32(0),cpu_to_fdt32(0),cpu_to_fdt32(10),
		cpu_to_fdt32(0),cpu_to_fdt32(1),cpu_to_fdt32(20),
		cpu_to_fdt32(1),cpu_to_fdt32(0),cpu_to_fdt32(40),
		cpu_to_fdt32(1),cpu_to_fdt32(1),cpu_to_fdt32(10),
	};
	check(tree!=NULL,"allocate a DT fixture");
	if(!tree)return;
	check(fixture_start(tree,storage_size),"create a two-node DT fixture");
	check(fixture_memory(tree,"memory@10000000",1,0x10000000,0x08000000)>=0&&
		fixture_memory(tree,"memory@20000000",1,0x20000000,0x08000000)>=0,
		"add two memory tuples");
	check(fixture_cpu(tree,"cpu@0",0,0)>=0&&fixture_cpu(tree,"cpu@1",0,1)>=0&&
		fixture_cpu(tree,"cpu@2",1,2)>=0&&fixture_cpu(tree,"cpu@3",1,3)>=0,
		"add four CPUs");
	check(fixture_distance(tree,distance,sizeof(distance)),"add directed distances");
	check(!numa_of_discover_tree(tree,&builder),"discover a two-node topology");
	check(builder&&builder->nr_memory==2&&builder->nr_cpu==4&&
		builder->nr_distance==2,"parse every memory tuple, CPU and distance");
	numa_builder_abort(builder);


	check(fixture_start(tree,storage_size),"create a sparse DT fixture");
	check(fixture_memory(tree,"memory@30000000",12,0x30000000,0x10000000)>=0&&
		fixture_cpu(tree,"cpu@0",5,0)>=0&&
		fixture_cpu(tree,"cpu@1",12,1)>=0,
		"add sparse CPU and memory nodes");
	check(!numa_of_discover_tree(tree,&builder),"discover sparse node IDs");
	check(builder&&builder->nr_memory==1,"sparse memory count");
	check(builder&&builder->nr_cpu==2,"sparse CPU count");
	check(builder&&builder->memory[0].fw_nid==12,"sparse memory node ID");
	bool sparse_cpu=false;
	if(builder)for(size_t i=0;i<builder->nr_cpu;i++)
		if(builder->cpu[i].fw_nid==5)sparse_cpu=true;
	check(sparse_cpu,"sparse CPU node ID");
	numa_builder_abort(builder);

	check(fixture_start(tree,storage_size),"create a four-node DT fixture");
	check(fixture_memory(tree,"memory@20000000",2,0x20000000,0x08000000)>=0&&
		fixture_memory(tree,"memory@30000000",5,0x30000000,0x08000000)>=0&&
		fixture_memory(tree,"memory@40000000",7,0x40000000,0x08000000)>=0,
		"add memory-only nodes");
	check(fixture_cpu(tree,"cpu@0",0,0)>=0&&
		fixture_cpu(tree,"cpu@1",5,1)>=0,
		"add a memory-less CPU node");
	check(!numa_of_discover_tree(tree,&builder),"discover four nodes");
	check(builder&&builder->nr_memory==3&&builder->nr_cpu==2,
		"memory-only and memory-less nodes are retained");
	numa_builder_abort(builder);

	const fdt32_t bad_distance[]={
		cpu_to_fdt32(0),cpu_to_fdt32(0),cpu_to_fdt32(20),
	};
	check(fixture_start(tree,storage_size),"create an invalid-distance fixture");
	check(fixture_memory(tree,"memory@10000000",0,0x10000000,0x08000000)>=0&&
		fixture_cpu(tree,"cpu@0",0,0)>=0&&
		fixture_distance(tree,bad_distance,sizeof(bad_distance)),
		"add an invalid distance");
	check(!numa_of_discover_tree(tree,&builder),"invalid distance retains ownership");
	check(builder&&builder->nr_memory==1&&builder->nr_cpu==1&&
		builder->nr_distance==0,"invalid distance is discarded alone");
	numa_builder_abort(builder);

	check(fixture_start(tree,storage_size),"create a malformed-memory fixture");
	int memory=fdt_add_subnode(tree,of_path_offset(tree,"/"),"memory");
	check(memory>=0&&fdt_setprop_string(tree,memory,"device_type","memory")>=0&&
		fdt_setprop_u32(tree,memory,"numa-node-id",0)>=0&&
		fdt_setprop_u32(tree,memory,"reg",0)>=0,
		"add a truncated memory property");
	check(numa_of_discover_tree(tree,&builder)==EINVAL&&!builder,
		"malformed memory cells reject the whole candidate");


	check(fixture_start(tree,storage_size),"create an overflowing-memory fixture");
	check(fixture_memory(
		tree,"memory@ffffffffffff0000",0,UINT64_MAX-0xffffU,0x20000
	)>=0,"add a wrapping memory range");
	check(numa_of_discover_tree(tree,&builder)==EINVAL&&!builder,
		"wrapping memory ranges reject the whole candidate");

	check(fixture_start(tree,storage_size),"create an UMA DT fixture");
	check(fixture_memory(tree,"memory@10000000",0,0x10000000,0x08000000)>=0&&
		fixture_cpu(tree,"cpu@0",0,0)>=0,
		"add an ordinary UMA description");
	int node=of_path_offset(tree,"/memory@10000000");
	check(node>=0&&fdt_delprop(tree,node,"numa-node-id")>=0,
		"remove the memory affinity");
	node=of_path_offset(tree,"/cpus/cpu@0");
	check(node>=0&&fdt_delprop(tree,node,"numa-node-id")>=0,
		"remove the CPU affinity");
	check(numa_of_discover_tree(tree,&builder)==ENODEV&&!builder,
		"a DT without NUMA properties keeps UMA fallback");
	free(tree);
}

static void test_locality(void){
	size_t tree_size=4096,srat_size=48+2*40+32;
	fdt tree=zalloc(tree_size);
	uint8_t*srat=acpi_fixture("SRAT",srat_size);
	numa_builder_t*builder=NULL;
	numa_topology_t*old=NULL,*topology=NULL;
	check(tree&&srat,"allocate locality fixtures");
	if(!tree||!srat)goto out;
	check(fixture_start(tree,tree_size),"create a locality tree");
	int bus=fdt_add_subnode(tree,of_path_offset(tree,"/"),"bus");
	check(bus>=0&&fdt_setprop_u32(tree,bus,"numa-node-id",0)>=0,
		"add an ancestor locality property");
	int device=bus>=0?fdt_add_subnode(tree,bus,"device"):-1;
	check(device>=0,"add a descendant device node");
	srat_memory_entry(srat,48,9,0x20000000,0x08000000,1);
	srat_memory_entry(srat,88,2,0x10000000,0x08000000,1);
	srat_generic_entry(srat,128,9,0,0x1219);
	builder=numa_builder_begin(NUMA_SOURCE_ACPI,true);
	check(builder&&!numa_srat_parse(srat,srat_size,NULL,0,builder),
		"parse a generic initiator and sparse PXMs");
	topology=numa_builder_finish(&builder);
	check(!builder,"a finished builder is cleared");
	check(topology&&topology->nr_nodes==2&&
		topology->nodes[0].pxm==2&&topology->nodes[1].pxm==9,
		"sparse PXMs map to compact node IDs");
	check(topology&&topology->nr_generic_initiators==1&&
		topology->generic_initiators[0].nid==1,
		"a generic initiator resolves through the PXM map");
	if(topology){
		old=numa_topology_get();
		check(!numa_replace_topology(topology),
			"publish the locality topology for lookup tests");
		check(numa_of_node_nid(tree,device)==0,
			"a device inherits its nearest DT ancestor's node");
		check(numa_of_node_nid(tree,of_path_offset(tree,"/"))==
			NUMA_NO_NODE,"an unaffiliated DT node reports an unknown node");
		check(numa_node_from_pxm(9)==1,"PXM lookup uses the published map");
		check(numa_pci_nid(0,0x1219)==1,
			"PCI initiator lookup uses segment and BDF");
		check(numa_pci_nid(0,0x1218)==NUMA_NO_NODE,
			"an unlisted PCI function remains unknown");
		if(old)check(!numa_replace_topology(old),
			"restore the previous topology after locality tests");
	}
out:
	numa_topology_put(topology);
	numa_topology_put(old);
	numa_builder_abort(builder);
	free(srat);
	free(tree);
}

static void test_acpi_memory_node_mapping(void){
	uint64_t base=0;
	numa_builder_t*builder;
	numa_topology_t*topology;
	check(first_usable_pages(&base,1),
		"ACPI memory-node mapping test needs one usable page");
	if(!base)return;
	builder=numa_builder_begin(NUMA_SOURCE_ACPI,true);
	check(builder!=NULL,"start an ACPI memory-node mapping fixture");
	if(!builder)return;
	check(!numa_builder_memory(
		builder,9,base,base+PAGE_SIZE,NUMA_RANGE_AFFINITY
	),"assign one real memory range to sparse ACPI PXM 9");
	topology=numa_builder_finish(&builder);
	check(topology&&topology->nr_nodes==1&&topology->max_nid==0,
		"sparse ACPI memory PXM maps to compact node zero");
	check(topology&&topology->nodes[0].has_memory&&
		topology->nodes[0].managed_bytes>=PAGE_SIZE,
		"the compact node owns its ACPI memory range");
	numa_topology_put(topology);
}

void test_numa(void){
	test_masks();
	test_sysfs_views();
	test_sysfs_mask_grammar();
	test_uma();
	test_sparse_and_distance();
	test_rejection();
	test_of_discovery();
	test_acpi_discovery();
	test_node_id_bounds();
	test_acpi_memory_node_mapping();
	test_locality();
	test_snapshot();
}
