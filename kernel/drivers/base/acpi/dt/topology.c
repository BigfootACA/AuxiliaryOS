/* SPDX-License-Identifier: LGPL-3.0-or-later */

#include"acpi-dt.h"
#include<kernel/core/of.h>
#include<stdlib.h>

static void read_clusters(const void*fdt,acpi_dt_topology*topology){
	topology->cluster_count=1;
	topology->clusters[0].node=-1;
	topology->clusters[0].core_count=(uint32_t)topology->core_count;
	int map=of_path_offset(fdt,"/cpus/cpu-map"),cluster;
	if(map<0){
		acpi_dt_warn("no cpu-map; one cluster of %zu cores",topology->core_count);
		return;
	}
	topology->cluster_count=0;
	fdt_for_each_subnode(cluster,fdt,map){
		if(topology->cluster_count>=ACPI_MAX_CLUSTERS){
			acpi_dt_warn("more than %u clusters; the rest are ignored",ACPI_MAX_CLUSTERS);
			break;
		}
		acpi_dt_cluster*entry=topology->clusters+topology->cluster_count;
		entry->node=cluster;
		entry->core_count=0;
		int core;
		fdt_for_each_subnode(core,fdt,cluster){
			int length;
			const uint32_t*phandle=fdt_getprop(fdt,core,"cpu",&length);
			if(!phandle||length!=sizeof(uint32_t))continue;
			int target=acpi_dt_node_by_phandle(fdt,fdt32_to_cpu(*phandle));
			for(size_t i=0;i<topology->core_count;i++)if(topology->cores[i].node==target){
				topology->cores[i].cluster=(uint32_t)topology->cluster_count;
				entry->core_count++;
				break;
			}
		}
		topology->cluster_count++;
	}
	if(!topology->cluster_count){
		topology->cluster_count=1;
		topology->clusters[0].node=-1;
		topology->clusters[0].core_count=(uint32_t)topology->core_count;
	}
}

static bool is_cpu(const void*fdt,int node){
	const char*type=fdt_getprop(fdt,node,"device_type",NULL);
	return type&&!strcmp(type,"cpu");
}

int acpi_dt_topology_read(const void*fdt,acpi_dt_topology*topology){
	int cpus,node;
	size_t count=0;
	memset(topology,0,sizeof(*topology));
	if((cpus=of_path_offset(fdt,"/cpus"))<0)return ENOENT;
	fdt_for_each_subnode(node,fdt,cpus)if(is_cpu(fdt,node))count++;
	if(!count)return ENOENT;
	if(!(topology->cores=calloc(count,sizeof(*topology->cores))))return ENOMEM;
	fdt_for_each_subnode(node,fdt,cpus){
		uint64_t mpidr;
		if(!is_cpu(fdt,node))continue;
		if(acpi_dt_get_reg(fdt,node,0,&mpidr,NULL)){
			acpi_dt_error("%s has no reg, so no MPIDR",fdt_get_name(fdt,node,NULL));
			acpi_dt_topology_free(topology);
			return ENOTSUP;
		}
		acpi_dt_core*core=topology->cores+topology->core_count;
		core->node=node;
		core->uid=(uint32_t)topology->core_count;
		core->mpidr=mpidr;
		core->cluster=0;
		core->enabled=acpi_dt_is_enabled(fdt,node);
		topology->core_count++;
	}
	read_clusters(fdt,topology);
	acpi_dt_info("%zu cores in %zu clusters",topology->core_count,topology->cluster_count);
	return 0;
}

void acpi_dt_topology_free(acpi_dt_topology*topology){
	free(topology->cores);
	memset(topology,0,sizeof(*topology));
}

size_t acpi_dt_topology_enabled(const acpi_dt_topology*topology){
	size_t count=0;
	for(size_t i=0;i<topology->core_count;i++)if(topology->cores[i].enabled)count++;
	return count;
}
