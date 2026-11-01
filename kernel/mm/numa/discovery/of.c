/* SPDX-License-Identifier: LGPL-3.0-or-later */

#define TAG "numa-of"
#include<defines.h>
#include<errno.h>
#include<stdint.h>
#include<stddef.h>
#include<stdbool.h>
#include<libfdt.h>
#include<kernel/core/log.h>
#include<kernel/core/fdt.h>
#include<kernel/core/of-tree.h>
#include<kernel/mm/numa.h>
#include"numa-source-private.h"

static int node_nid(fdt tree,int node,uint32_t*nid){
	int error=fdt_getprop_u32(tree,node,"numa-node-id",0,nid);
	if(error==-FDT_ERR_NOTFOUND)return ENODEV;
	return error<0?EINVAL:0;
}

static int inherited_nid(fdt tree,int node,uint32_t*nid){
	do{
		int error=node_nid(tree,node,nid);
		if(error!=ENODEV)return error;
		node=fdt_parent_offset(tree,node);
	}while(node>=0);
	return ENODEV;
}

int numa_of_node_nid(const void*tree,int node){
	fdt fdt_tree=(fdt)tree;
	of_node of={.fdt=&fdt_tree,.node=node};
	if(!fdt_tree||node<0||fdt_check_header(fdt_tree))return NUMA_NO_NODE;
	return of_node_to_nid(&of);
}

int of_node_to_nid(of_node*node){
	uint32_t nid=0;
	numa_topology_t*topology=numa_topology_get();
	int result=NUMA_NO_NODE;
	if(!topology||!topology->enabled||topology->source==NUMA_SOURCE_UMA)goto out;
	if(of_get_numa_id(node,&nid)||nid>=NUMA_MAX_NODES)goto out;
	numa_node_t info;
	if(numa_node_get((int)nid,&info)||!info.possible)goto out;
	result=(int)nid;
out:
	numa_topology_put(topology);
	return result;
}

static bool nid_known(numa_builder_t*builder,uint32_t nid){
	for(size_t i=0;i<builder->nr_memory;i++)
		if(builder->memory[i].fw_nid==nid)return true;
	for(size_t i=0;i<builder->nr_cpu;i++)
		if(builder->cpu[i].fw_nid==nid)return true;
	return false;
}

static bool node_type(fdt tree,int node,const char*type){
	int len;
	const char*value=fdt_stringlist_get(tree,node,"device_type",0,&len);
	return value&&len==(int)strlen(type)&&!memcmp(value,type,(size_t)len);
}

static int parse_memory(numa_builder_t*builder,fdt tree){
	int root=fdt_path_offset(tree,"/"),node;
	int item;
	if(root<0)return EINVAL;
	item=(fdt_get_address_cells(tree,root)+
		fdt_get_size_cells(tree,root))*sizeof(fdt32_t);
	if(item<=0)return EINVAL;
	for(node=fdt_first_subnode(tree,root);node>=0;node=fdt_next_subnode(tree,node)){
		uint32_t nid;
		int error,len;
		const void*reg;
		if(!fdt_is_enabled(tree,node)||!node_type(tree,node,"memory"))continue;
		error=node_nid(tree,node,&nid);
		if(error==ENODEV)continue;
		if(error||nid>=NUMA_MAX_NODES)return EINVAL;
		reg=fdt_getprop(tree,node,"reg",&len);
		if(!reg||len<=0||item<=0||len%item)return EINVAL;
		for(unsigned index=0;index<(unsigned)(len/item);index++){
			uint64_t base,size;
			if(!fdt_get_reg(tree,node,(int)index,&base,&size)||!size||
				base>UINT64_MAX-size)return EINVAL;
			error=numa_builder_memory(
				builder,nid,base,base+size,NUMA_RANGE_AFFINITY
			);
			if(error)return error;
		}
	}
	return 0;
}

static int parse_cpus(numa_builder_t*builder,fdt tree){
	int cpus=fdt_path_offset(tree,"/cpus"),node;
	if(cpus==-FDT_ERR_NOTFOUND)return 0;
	if(cpus<0)return EINVAL;
	for(node=fdt_first_subnode(tree,cpus);node>=0;node=fdt_next_subnode(tree,node)){
		uint64_t firmware_id;
		uint32_t nid;
		int error;
		if(!fdt_is_enabled(tree,node)||!node_type(tree,node,"cpu"))continue;
		error=inherited_nid(tree,node,&nid);
		if(error==ENODEV)continue;
		if(error||nid>=NUMA_MAX_NODES||
			!fdt_get_reg_with_parent(tree,node,cpus,0,&firmware_id,NULL))
			return EINVAL;
		error=numa_builder_cpu(builder,firmware_id,nid,true);
		if(error)return error;
	}
	return 0;
}

static int parse_distance(numa_builder_t*builder,fdt tree){
	int map=fdt_node_offset_by_compatible(tree,-1,"numa-distance-map-v1");
	int len,count;
	const fdt32_t*matrix;
	if(map==-FDT_ERR_NOTFOUND)return 0;
	if(map<0)return EINVAL;
	matrix=fdt_getprop(tree,map,"distance-matrix",&len);
	if(!matrix||len<=0||len%(3*(int)sizeof(fdt32_t)))goto invalid;
	count=len/(int)sizeof(fdt32_t);
	for(int i=0;i<count;i+=3){
		uint32_t from=fdt32_to_cpu(matrix[i]);
		uint32_t to=fdt32_to_cpu(matrix[i+1]);
		uint32_t distance=fdt32_to_cpu(matrix[i+2]);
		if(from>=NUMA_MAX_NODES||to>=NUMA_MAX_NODES||
			!nid_known(builder,from)||!nid_known(builder,to)||
			(from==to&&distance!=NUMA_DIST_LOCAL)||
			(from!=to&&(distance<=NUMA_DIST_LOCAL||
			distance>NUMA_DIST_UNREACHABLE)))goto invalid;
		for(int j=0;j<i;j+=3)
			if(fdt32_to_cpu(matrix[j])==from&&
				fdt32_to_cpu(matrix[j+1])==to&&
				fdt32_to_cpu(matrix[j+2])!=distance)goto invalid;
	}
	for(int i=0;i<count;i+=3){
		if(fdt32_to_cpu(matrix[i])==fdt32_to_cpu(matrix[i+1]))continue;
		int error=numa_builder_distance(
			builder,fdt32_to_cpu(matrix[i]),fdt32_to_cpu(matrix[i+1]),
			(uint8_t)fdt32_to_cpu(matrix[i+2])
		);
		if(error)return error;
	}
	return 0;
invalid:
	log_warn("invalid device-tree NUMA distance matrix, using defaults");
	return 0;
}

int numa_of_discover_tree(fdt tree,numa_builder_t**out){
	numa_builder_t*builder;
	bool found=false;
	int node,error;
	if(!out||!tree||fdt_check_header(tree))return EINVAL;
	*out=NULL;
	for(node=fdt_first_subnode(tree,fdt_path_offset(tree,"/"));node>=0;
		node=fdt_next_subnode(tree,node)){
		uint32_t nid;
		if(fdt_is_enabled(tree,node)&&node_type(tree,node,"memory")&&
			node_nid(tree,node,&nid)==0){found=true;break;}
	}
	int cpus=fdt_path_offset(tree,"/cpus");
	for(node=cpus>=0?fdt_first_subnode(tree,cpus):-1;!found&&node>=0;
		node=fdt_next_subnode(tree,node)){
		uint32_t nid;
		if(fdt_is_enabled(tree,node)&&node_type(tree,node,"cpu")&&
			inherited_nid(tree,node,&nid)==0)found=true;
	}
	if(!found)return ENODEV;
	builder=numa_builder_begin(NUMA_SOURCE_OF,true);
	if(!builder)return ENOMEM;
	error=parse_memory(builder,tree);
	if(!error)error=parse_cpus(builder,tree);
	if(!error)error=parse_distance(builder,tree);
	if(error){
		numa_builder_abort(builder);
		return error;
	}
	*out=builder;
	return 0;
}

static int numa_of_discover(numa_builder_t**out){
	if(!fdt_address)return ENODEV;
	return numa_of_discover_tree(fdt_address,out);
}

REGISTER_NUMA_SOURCE(of){
	.name="of",
	.source=NUMA_SOURCE_OF,
	.priority=10,
	.discover=numa_of_discover,
};
