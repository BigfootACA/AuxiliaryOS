/* SPDX-License-Identifier: LGPL-3.0-or-later */
/* _LPI from the tree's PSCI power domains and their idle states. */

#include"acpi-dt.h"
#include<stdio.h>

#define LPI_REVISION 0
#define LPI_MAX_STATES 8
#define LPI_FLAG_ENABLED 1
#define LPI_ARCH_FLAG_DEBUGGER 0x20
#define LPI_ENTRY_BIT_WIDTH 32
#define LPI_ENTRY_ACCESS_SIZE 3
#define LPI_WFI_PARAMETER 0xffffffffULL
#define LPI_LEVEL_FIELD_BITS 4
#define LPI_LEVEL_FIELD_MASK 0xf
#define LPI_PSCI_EXTENDED_FORMAT (1ULL<<30)
#define LPI_PSCI_POWER_LEVEL_MASK 0x03000000ULL
#define LPI_NAME_MAX 32

static void add_state(
	aml_bytes*states,uint64_t residency,uint64_t latency,uint32_t arch_flags,bool enables_parent,
	bool processor,uint64_t parameter,const char*name
){
	aml_bytes elements,resources;
	aml_bytes_init(&elements);
	aml_gen_integer(&elements,residency);
	aml_gen_integer(&elements,latency);
	aml_gen_integer(&elements,LPI_FLAG_ENABLED);
	aml_gen_integer(&elements,arch_flags);
	aml_gen_integer(&elements,0);
	aml_gen_integer(&elements,enables_parent?1:0);
	aml_bytes_init(&resources);
	if(processor){
		aml_gen_rd_register(&resources,AML_RD_REGISTER_FUNCTIONAL,LPI_ENTRY_BIT_WIDTH,0,parameter,LPI_ENTRY_ACCESS_SIZE);
		aml_gen_resources(&elements,&resources);
		aml_bytes_free(&resources);
	}else aml_gen_integer(&elements,parameter);
	aml_gen_rd_register(&resources,AML_RD_REGISTER_SYSTEM_MEMORY,0,0,0,0);
	aml_gen_resources(&elements,&resources);
	aml_gen_resources(&elements,&resources);
	aml_bytes_free(&resources);
	aml_gen_string(&elements,name);
	aml_gen_package(states,10,&elements);
	aml_bytes_free(&elements);
}

static int power_domain(const void*fdt,int node,const char*which){
	int length,names_length,offset=0,index=0;
	const uint32_t*domains=fdt_getprop(fdt,node,"power-domains",&length);
	if(!domains)return -FDT_ERR_NOTFOUND;
	length/=(int)sizeof(uint32_t);
	if(!which)return acpi_dt_node_by_phandle(fdt,fdt32_to_cpu(domains[0]));
	const char*names=fdt_getprop(fdt,node,"power-domain-names",&names_length);
	if(!names)return -FDT_ERR_NOTFOUND;
	while(offset<names_length&&index<length){
		if(!strcmp(names+offset,which))return acpi_dt_node_by_phandle(fdt,fdt32_to_cpu(domains[index]));
		offset+=(int)strlen(names+offset)+1;
		index++;
	}
	return -FDT_ERR_NOTFOUND;
}

static uint64_t level_id(uint64_t parameter){
	return parameter&LPI_PSCI_EXTENDED_FORMAT?0:parameter&LPI_PSCI_POWER_LEVEL_MASK;
}

/* A domain's idle states; a vendor tree gives a core's own as the CPU node's cpu-idle-states instead. */
static const uint32_t*domain_states(const void*fdt,int domain,int cpu,int*length){
	const uint32_t*states;
	if(domain<0)return NULL;
	states=fdt_getprop(fdt,domain,"domain-idle-states",length);
	if(!states&&cpu>=0&&domain==power_domain(fdt,cpu,"psci"))states=fdt_getprop(fdt,cpu,"cpu-idle-states",length);
	return states;
}

static bool deepest_parameter(const void*fdt,int domain,int cpu,uint64_t*parameter){
	int length;
	const uint32_t*states=domain_states(fdt,domain,cpu,&length);
	if(!states)return false;
	length/=(int)sizeof(uint32_t);
	if(length>LPI_MAX_STATES)length=LPI_MAX_STATES;
	for(int i=length-1;i>=0;i--){
		int state=acpi_dt_node_by_phandle(fdt,fdt32_to_cpu(states[i]));
		if(state>=0&&!acpi_dt_get_integer(fdt,state,"arm,psci-suspend-param",parameter))return true;
	}
	return false;
}

static bool add_object(aml_bytes*body,acpi_dt_context*context,int cpu,int domain,int child,uint32_t level,const char*lpr){
	aml_bytes list,object;
	uint64_t parameter,child_parameter=0;
	int length;
	size_t count=0;
	bool processor=level==DSDT_LPI_LEVEL_PROCESSOR;
	char name[LPI_NAME_MAX];
	const void*fdt=context->fdt;
	const uint32_t*states=domain_states(fdt,domain,cpu,&length);
	if(!states)return false;
	length/=(int)sizeof(uint32_t);
	if(length>LPI_MAX_STATES)length=LPI_MAX_STATES;
	if(!processor&&!deepest_parameter(fdt,child,cpu,&child_parameter)){
		acpi_dt_warn("%s has no child state to extend; no _LPI",fdt_get_name(fdt,domain,NULL));
		return false;
	}
	aml_bytes_init(&list);
	if(processor){
		snprintf(name,sizeof(name),"%s.C1",lpr);
		add_state(&list,0,0,0,false,true,LPI_WFI_PARAMETER,name);
		count++;
	}
	for(int i=0;i<length;i++){
		int state=acpi_dt_node_by_phandle(fdt,fdt32_to_cpu(states[i]));
		if(state<0)continue;
		if(acpi_dt_get_integer(fdt,state,"arm,psci-suspend-param",&parameter)){
			acpi_dt_warn("%s states no PSCI suspend parameter; skipped",fdt_get_name(fdt,state,NULL));
			continue;
		}
		if(!processor&&parameter<=child_parameter){
			acpi_dt_warn(
				"%s parameter 0x%llx does not extend its child 0x%llx; skipped",
				fdt_get_name(fdt,state,NULL),(unsigned long long)parameter,(unsigned long long)child_parameter
			);
			continue;
		}
		bool deepest=i==length-1;
		if(processor)snprintf(name,sizeof(name),"%s.C%u",lpr,(unsigned)(parameter&LPI_LEVEL_FIELD_MASK));
		else if(level==DSDT_LPI_LEVEL_SYSTEM&&deepest)snprintf(name,sizeof(name),"%s.DRIPS",lpr);
		else snprintf(name,sizeof(name),"%s.D%u",lpr,(unsigned)((parameter>>(level*LPI_LEVEL_FIELD_BITS))&LPI_LEVEL_FIELD_MASK));
		uint64_t residency=0,latency=0;
		acpi_dt_get_integer(fdt,state,"min-residency-us",&residency);
		acpi_dt_get_integer(fdt,state,"exit-latency-us",&latency);
		/* A container state's entry value is what it adds over its child's. */
		add_state(
			&list,residency,latency,level==DSDT_LPI_LEVEL_SYSTEM&&deepest?LPI_ARCH_FLAG_DEBUGGER:0,
			deepest&&level!=DSDT_LPI_LEVEL_SYSTEM,processor,
			processor?parameter:(parameter-level_id(parameter))-(child_parameter-level_id(child_parameter)),name
		);
		count++;
	}
	if(!count){
		aml_bytes_free(&list);
		return false;
	}
	if(processor||!deepest_parameter(fdt,domain,cpu,&parameter))parameter=0;
	aml_bytes_init(&object);
	aml_gen_integer(&object,LPI_REVISION);
	aml_gen_integer(&object,level_id(parameter));
	aml_gen_integer(&object,count);
	aml_bytes_append_bytes(&object,&list);
	aml_bytes_free(&list);
	aml_gen_package(&list,3+count,&object);
	aml_gen_name_bytes(body,"_LPI",&list);
	aml_bytes_free(&object);
	aml_bytes_free(&list);
	return true;
}

bool dsdt_add_processor_lpi(aml_bytes*body,acpi_dt_context*context,int cpu,size_t cluster,size_t seat){
	char lpr[LPI_NAME_MAX];
	snprintf(lpr,sizeof(lpr),"KryoCluster%uCore%u",(unsigned)cluster,(unsigned)seat);
	return add_object(body,context,cpu,power_domain(context->fdt,cpu,"psci"),-FDT_ERR_NOTFOUND,DSDT_LPI_LEVEL_PROCESSOR,lpr);
}

bool dsdt_add_container_lpi(aml_bytes*body,acpi_dt_context*context,int cpu,uint32_t level,size_t cluster){
	char lpr[LPI_NAME_MAX];
	int child=-FDT_ERR_NOTFOUND,domain=power_domain(context->fdt,cpu,"psci");
	for(uint32_t depth=0;depth<level&&domain>=0;depth++){
		child=domain;
		domain=power_domain(context->fdt,domain,NULL);
	}
	if(level==DSDT_LPI_LEVEL_SYSTEM)snprintf(lpr,sizeof(lpr),"platform");
	else snprintf(lpr,sizeof(lpr),"L3Cluster%u",(unsigned)cluster);
	return add_object(body,context,cpu,domain,child,level,lpr);
}
