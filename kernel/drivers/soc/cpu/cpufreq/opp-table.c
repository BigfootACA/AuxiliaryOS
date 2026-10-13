/* SPDX-License-Identifier: LGPL-3.0-or-later */
/* Operating-points-v2 parsing shared by CPU frequency drivers. */

#include<defines.h>
#include<assert.h>
#include<errno.h>
#include<limits.h>
#include<stdint.h>
#include<stddef.h>
#include<stdbool.h>
#include<stdlib.h>
#include<string.h>
#include<stdio.h>
#include<libfdt.h>
#include<kernel/core/fdt.h>
#include<kernel/core/of.h>
#include<kernel/soc/cpufreq.h>
#include<platform.h>
#include"cpufreq-domain.h"

static int cpufreq_cpu_icc_count(cpu*processor,size_t*count){
	const fdt32_t*list;
	of_node provider;
	fdt tree;
	uint32_t phandle,cells;
	int length,pos=0,endpoints=0,r;
	if(count)*count=0;
	if(unlikely(!processor||!count||!(tree=of_node_get_fdt(&processor->of))))return EINVAL;
	list=fdt_getprop(tree,processor->of.node,"interconnects",&length);
	if(!list)return length==-FDT_ERR_NOTFOUND?0:EINVAL;
	if(length<=0||length%(int)sizeof(*list))return EINVAL;
	length/=(int)sizeof(*list);
	while(pos<length){
		phandle=fdt32_to_cpu(list[pos++]);
		if(!phandle)return EINVAL;
		if((r=of_find_node_by_phandle(&processor->of,phandle,&provider))!=0)return r;
		if(of_read_u32(&provider,"#interconnect-cells",&cells)!=0||cells>OF_MAX_PHANDLE_ARGS||cells>(uint32_t)(length-pos))return EINVAL;
		pos+=(int)cells;
		endpoints++;
	}
	if(endpoints<=0||(endpoints&1))return EINVAL;
	*count=(size_t)endpoints/2U;
	return 0;
}

void cpufreq_opp_table_free(cpufreq_opp*opps,size_t opp_count){
	if(!opps)return;
	for(size_t i=0;i<opp_count;i++)free(opps[i].peak_kbps);
	free(opps);
}

void cpufreq_opp_sort(cpufreq_opp*opps,size_t count){
	for(size_t i=1;i<count;i++){
		cpufreq_opp value=opps[i];
		size_t j=i;
		while(j&&opps[j-1].frequency_hz>value.frequency_hz){
			opps[j]=opps[j-1];
			j--;
		}
		opps[j]=value;
	}
}

static bool cpufreq_opp_table_compatible(fdt tree,int node){
	static const char*const compatibles[]={
		"operating-points-v2",
		"allwinner,sun50i-h6-operating-points",
		"allwinner,sun50i-a100-operating-points",
		"allwinner,sun50i-h616-operating-points",
	};
	for(size_t i=0;i<ARRAY_SIZE(compatibles);i++)if(fdt_node_check_compatible(tree,node,compatibles[i])==0)return true;
	return false;
}

static int cpufreq_opp_supported(fdt tree,int node,const cpufreq_opp_parse_config*config,bool*supported){
	const fdt32_t*property;
	size_t levels,cells,groups;
	int length;
	if(unlikely(!tree||node<0||!supported))return EINVAL;
	*supported=true;
	property=fdt_getprop(tree,node,"opp-supported-hw",&length);
	if(!property)return length==-FDT_ERR_NOTFOUND?0:EINVAL;
	*supported=false;
	if(!config||!config->supported_hw||!config->supported_hw_count)return 0;
	if(length<=0||length%(int)sizeof(*property))return EINVAL;
	levels=config->supported_hw_count;
	cells=(size_t)length/sizeof(*property);
	if(cells%levels)return EINVAL;
	groups=cells/levels;
	for(size_t i=0;i<groups;i++){
		bool match=true;
		for(size_t j=0;j<levels;j++)if(!(fdt32_to_cpu(property[i*levels+j])&config->supported_hw[j])){
			match=false;
			break;
		}
		if(match){
			*supported=true;
			break;
		}
	}
	return 0;
}

int cpufreq_opp_table_parse_v2_config(cpu*processor,const cpufreq_opp_parse_config*config,cpufreq_opp**out,size_t*out_count,size_t*out_icc_count){
	const fdt32_t*property;
	char microvolt_property[64];
	of_phandle_args table;
	cpufreq_opp*opps=NULL;
	fdt tree;
	size_t count=0,icc_count=0,index=0;
	int child,length,r;
	bool supported;
	if(out)*out=NULL;
	if(out_count)*out_count=0;
	if(out_icc_count)*out_icc_count=0;
	if(unlikely(!processor||!out||!out_count||!out_icc_count))return EINVAL;
	if(config&&((config->supported_hw_count&&!config->supported_hw)||(config->supported_hw&&!config->supported_hw_count)))return EINVAL;
	if(config&&config->prop_name){
		if(!*config->prop_name||snprintf(microvolt_property,sizeof(microvolt_property),"opp-microvolt-%s",config->prop_name)>=(int)sizeof(microvolt_property))
			return EINVAL;
	}else strlcpy(microvolt_property,"opp-microvolt",sizeof(microvolt_property));
	if((r=of_parse_phandle_with_fixed_args(&processor->of,"operating-points-v2",0,0,&table))!=0)return r==ENOENT?ENODEV:r;
	if(!(tree=of_node_get_fdt(&table.node))||!cpufreq_opp_table_compatible(tree,table.node.node))return EINVAL;
	if((r=cpufreq_cpu_icc_count(processor,&icc_count))!=0)return r;
	for(child=fdt_first_subnode(tree,table.node.node);child>=0;child=fdt_next_subnode(tree,child)){
		if(!fdt_is_enabled(tree,child))continue;
		if((r=cpufreq_opp_supported(tree,child,config,&supported))!=0)return r;
		if(supported)count++;
	}
	if(!count)return ENODEV;
	if(count>UINT_MAX)return EOVERFLOW;
	if(count>SIZE_MAX/sizeof(*opps))return EOVERFLOW;
	opps=zalloc(count*sizeof(*opps));
	if(!opps)return ENOMEM;
	for(child=fdt_first_subnode(tree,table.node.node);child>=0;child=fdt_next_subnode(tree,child)){
		cpufreq_opp*opp;
		uint64_t frequency;
		if(!fdt_is_enabled(tree,child))continue;
		if((r=cpufreq_opp_supported(tree,child,config,&supported))!=0)goto fail;
		if(!supported)continue;
		opp=&opps[index];
		if(fdt_getprop_u64(tree,child,"opp-hz",0,&frequency)<0||!frequency||frequency>(uint64_t)INT64_MAX){
			r=EINVAL;
			goto fail;
		}
		opp->frequency_hz=frequency;
		property=fdt_getprop(tree,child,microvolt_property,&length);
		if(!property&&length==-FDT_ERR_NOTFOUND&&config&&config->prop_name)
			property=fdt_getprop(tree,child,"opp-microvolt",&length);
		if(property){
			if(length!=(int)sizeof(*property)&&length!=3*(int)sizeof(*property)){
				r=EINVAL;
				goto fail;
			}
			opp->microvolt=fdt32_to_cpu(property[0]);
			if(length==3*(int)sizeof(*property)){
				opp->microvolt_min=fdt32_to_cpu(property[1]);
				opp->microvolt_max=fdt32_to_cpu(property[2]);
			}else opp->microvolt_min=opp->microvolt_max=opp->microvolt;
			if(!opp->microvolt||!opp->microvolt_min||!opp->microvolt_max||opp->microvolt<opp->microvolt_min||opp->microvolt>opp->microvolt_max){
				r=EINVAL;
				goto fail;
			}
		}else if(length!=-FDT_ERR_NOTFOUND){
			r=EINVAL;
			goto fail;
		}
		property=fdt_getprop(tree,child,"clock-latency-ns",&length);
		if(property){
			if(length!=(int)sizeof(*property)){
				r=EINVAL;
				goto fail;
			}
			opp->clock_latency_ns=fdt32_to_cpu(property[0]);
		}else if(length!=-FDT_ERR_NOTFOUND){
			r=EINVAL;
			goto fail;
		}
		property=fdt_getprop(tree,child,"opp-peak-kBps",&length);
		if(property){
			if(length<0||length%(int)sizeof(*property)||(size_t)length/sizeof(*property)!=icc_count){
				r=EINVAL;
				goto fail;
			}
		}else if(length!=-FDT_ERR_NOTFOUND){
			r=EINVAL;
			goto fail;
		}
		opp->peak_count=icc_count;
		if(icc_count){
			if(icc_count>SIZE_MAX/sizeof(*opp->peak_kbps)){
				r=EOVERFLOW;
				goto fail;
			}
			opp->peak_kbps=zalloc(icc_count*sizeof(*opp->peak_kbps));
			if(!opp->peak_kbps){
				r=ENOMEM;
				goto fail;
			}
			if(property)for(size_t i=0;i<icc_count;i++)opp->peak_kbps[i]=fdt32_to_cpu(property[i]);
		}
		opp->boost=fdt_getprop(tree,child,"turbo-mode",NULL)!=NULL;
		opp->suspend=fdt_getprop(tree,child,"opp-suspend",NULL)!=NULL;
		index++;
	}
	cpufreq_opp_sort(opps,count);
	for(size_t i=1;i<count;i++)if(opps[i-1].frequency_hz==opps[i].frequency_hz){
		r=EEXIST;
		goto fail;
	}
	for(size_t i=0;i<count;i++)opps[i].driver_index=(unsigned)i;
	*out=opps;
	*out_count=count;
	*out_icc_count=icc_count;
	return 0;
fail:
	cpufreq_opp_table_free(opps,count);
	return r;
}

int cpufreq_opp_table_parse_v2(cpu*processor,cpufreq_opp**out,size_t*out_count,size_t*out_icc_count){
	return cpufreq_opp_table_parse_v2_config(processor,NULL,out,out_count,out_icc_count);
}
