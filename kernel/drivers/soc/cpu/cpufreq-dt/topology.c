/* SPDX-License-Identifier: LGPL-3.0-or-later */
/* CPU OPP-table discovery and frequency-domain topology. */

#include<defines.h>
#include<errno.h>
#include<stddef.h>
#include<stdbool.h>
#include<stdlib.h>
#include<libfdt.h>
#include<kernel/core/of.h>
#include<platform.h>
#include"cpufreq-dt.h"

typedef struct cpufreq_dt_cpu{
	cpu*processor;
	of_node table;
	bool shared;
}cpufreq_dt_cpu;

cpufreq_dt_opp_variant cpufreq_dt_table_variant(of_node*table){
	if(of_is_compatible(table,"allwinner,sun50i-h6-operating-points"))return CPUFREQ_DT_OPP_SUN50I_H6;
	if(of_is_compatible(table,"allwinner,sun50i-a100-operating-points"))return CPUFREQ_DT_OPP_SUN50I_A100;
	if(of_is_compatible(table,"allwinner,sun50i-h616-operating-points"))return CPUFREQ_DT_OPP_SUN50I_H616;
	return CPUFREQ_DT_OPP_GENERIC;
}

static bool cpufreq_dt_table_compatible(of_node*table){
	return of_is_compatible(table,"operating-points-v2")||cpufreq_dt_table_variant(table)!=CPUFREQ_DT_OPP_GENERIC;
}

static bool cpufreq_dt_same_node(of_node*a,of_node*b){
	return a&&b&&of_node_get_fdt(a)==of_node_get_fdt(b)&&a->node==b->node;
}

int cpufreq_dt_cpu_table(cpu*processor,of_node*table,bool*shared){
	of_phandle_args args;
	fdt tree;
	int r;
	if(unlikely(!processor||!table||!shared))return EINVAL;
	if((r=of_parse_phandle_with_fixed_args(&processor->of,"operating-points-v2",0,0,&args))!=0)return r==ENOENT||r==ENODEV?ENODEV:r;
	tree=of_node_get_fdt(&args.node);
	if(!tree||!cpufreq_dt_table_compatible(&args.node))return EINVAL;
	*table=args.node;
	*shared=fdt_getprop(tree,args.node.node,"opp-shared",NULL)!=NULL;
	return 0;
}

int cpufreq_dt_collect_cpus(cpufreq_dt*owner){
	cpufreq_dt_cpu*descs=NULL;
	size_t count=0,index=0,used;
	int r;
	for(size_t i=0;i<ARRAY_SIZE(cpus_virt_map);i++){
		cpu*processor=cpus_virt_map[i];
		of_node table;
		bool shared;
		if(!processor||!of_node_get_fdt(&processor->of))continue;
		r=cpufreq_dt_cpu_table(processor,&table,&shared);
		if(r==ENODEV)continue;
		if(r)return r;
		count++;
	}
	if(!count)return ENODEV;
	if(count>SIZE_MAX/sizeof(*descs)||count>SIZE_MAX/sizeof(*owner->domains))return EOVERFLOW;
	descs=zalloc(count*sizeof(*descs));
	owner->domains=zalloc(count*sizeof(*owner->domains));
	if(!descs||!owner->domains){
		free(descs);
		return ENOMEM;
	}
	for(size_t i=0;i<ARRAY_SIZE(cpus_virt_map);i++){
		cpu*processor=cpus_virt_map[i];
		if(!processor||!of_node_get_fdt(&processor->of))continue;
		r=cpufreq_dt_cpu_table(processor,&descs[index].table,&descs[index].shared);
		if(r==ENODEV)continue;
		if(r)goto fail;
		descs[index++].processor=processor;
	}
	for(size_t i=0;i<count;i++){
		cpufreq_dt_domain*domain=NULL;
		if(descs[i].shared)for(size_t j=0;j<owner->domain_count;j++)
			if(owner->domains[j].shared&&cpufreq_dt_same_node(&owner->domains[j].table,&descs[i].table)){
				domain=&owner->domains[j];
				break;
			}
		if(!domain){
			domain=&owner->domains[owner->domain_count++];
			domain->owner=owner;
			domain->table=descs[i].table;
			domain->shared=descs[i].shared;
		}
		domain->cpu_count++;
	}
	for(size_t i=0;i<owner->domain_count;i++){
		cpufreq_dt_domain*domain=&owner->domains[i];
		if(domain->cpu_count>SIZE_MAX/sizeof(*domain->cpus)){
			r=EOVERFLOW;
			goto fail;
		}
		domain->cpus=zalloc(domain->cpu_count*sizeof(*domain->cpus));
		if(!domain->cpus){
			r=ENOMEM;
			goto fail;
		}
	}
	for(size_t i=0;i<count;i++){
		cpufreq_dt_domain*domain=NULL;
		for(size_t j=0;j<owner->domain_count;j++){
			cpufreq_dt_domain*candidate=&owner->domains[j];
			bool match=descs[i].shared&&candidate->shared&&cpufreq_dt_same_node(&candidate->table,&descs[i].table);
			if(!match)match=!descs[i].shared&&!candidate->shared&&!candidate->cpus[0];
			if(match){
				domain=candidate;
				break;
			}
		}
		if(unlikely(!domain)){
			r=EFAULT;
			goto fail;
		}
		for(used=0;used<domain->cpu_count&&domain->cpus[used];used++);
		if(unlikely(used==domain->cpu_count)){
			r=EOVERFLOW;
			goto fail;
		}
		domain->cpus[used]=descs[i].processor;
	}
	free(descs);
	return 0;
fail:
	free(descs);
	return r;
}
