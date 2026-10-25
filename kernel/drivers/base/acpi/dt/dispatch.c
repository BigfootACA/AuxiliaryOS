/* SPDX-License-Identifier: LGPL-3.0-or-later */

#include"acpi-dt.h"
#include<stdlib.h>

#define SERIAL_TYPE_GENI_7_372MHZ 0x13
#define SERIAL_FALLBACK_COMPATIBLE "qcom,geni-debug-uart"
#define SERIAL_FIRST_PORT_ALIAS "serial0"

static const struct{
	const char*compatible;
	uint16_t type;
}serial_kinds[]={
	{"qcom,geni-debug-uart",SERIAL_TYPE_GENI_7_372MHZ},
	{"qcom,geni-uart",SERIAL_TYPE_GENI_7_372MHZ},
};

static bool serial_kind(const void*fdt,int node,uint16_t*type){
	if(node<0)return false;
	for(size_t i=0;i<ARRAY_SIZE(serial_kinds);i++)if(acpi_dt_is_compatible(fdt,node,serial_kinds[i].compatible)){
		*type=serial_kinds[i].type;
		return true;
	}
	return false;
}

int acpi_dt_find_console(const void*fdt,acpi_dt_console*console){
	const char*options;
	uint16_t type;
	int node=acpi_dt_stdout_node(fdt,&options);
	if(!serial_kind(fdt,node,&type)){
		if(node>=0)acpi_dt_warn("stdout-path names %s, which is not a known serial port",fdt_get_name(fdt,node,NULL));
		options=NULL;
		node=acpi_dt_node_by_alias(fdt,SERIAL_FIRST_PORT_ALIAS);
		if(!serial_kind(fdt,node,&type)){
			node=acpi_dt_find_compatible(fdt,SERIAL_FALLBACK_COMPATIBLE);
			if(!serial_kind(fdt,node,&type))return ENOENT;
		}
	}
	memset(console,0,sizeof(*console));
	int error=acpi_dt_get_reg(fdt,node,0,&console->base,&console->size);
	if(error){
		acpi_dt_error("%s has no reg",fdt_get_name(fdt,node,NULL));
		return error;
	}
	console->node=node;
	console->options=options;
	console->type=type;
	console->has_interrupt=!acpi_dt_get_interrupt(fdt,node,0,&console->gsi,NULL);
	acpi_dt_info(
		"%s, type 0x%02x, 0x%llx size 0x%llx, GSIV %u",fdt_get_name(fdt,node,NULL),console->type,
		(unsigned long long)console->base,(unsigned long long)console->size,console->gsi
	);
	return 0;
}

/* "115200n8" or "115200n8r"; anything else SPCR cannot express. */
bool acpi_dt_parse_line(const char*options,acpi_dt_line*line){
	memset(line,0,sizeof(*line));
	if(!options)return true;
	while(*options>='0'&&*options<='9')line->baud=line->baud*10+(uint32_t)(*options++-'0');
	if(!*options)return true;
	if(*options++!='n'){
		memset(line,0,sizeof(*line));
		return false;
	}
	while(*options>='0'&&*options<='9')options++;
	if(*options=='r'){
		line->rts_cts=true;
		options++;
	}
	if(*options){
		memset(line,0,sizeof(*line));
		return false;
	}
	return true;
}

void acpi_dt_dbg2_record(acpi_dt_dbg2_ports*ports,const acpi_dt_dbg2_port*port){
	size_t slot;
	if(ports->count>=DBG2_MAX_PORTS){
		acpi_dt_warn("more than %u debug ports; 0x%llx is not published",DBG2_MAX_PORTS,(unsigned long long)port->base[0]);
		return;
	}
	if(port->type==DBG2_PORT_SERIAL&&ports->count){
		memmove(ports->entries+1,ports->entries,ports->count*sizeof(*port));
		memmove(ports->names+1,ports->names,ports->count*sizeof(ports->names[0]));
		slot=0;
	}else slot=ports->count;
	ports->entries[slot]=*port;
	memset(ports->names[slot],0,sizeof(ports->names[slot]));
	if(port->name)strncpy(ports->names[slot],port->name,sizeof(ports->names[slot])-1);
	ports->count++;
	for(size_t i=0;i<ports->count;i++)ports->entries[i].name=ports->names[i][0]?ports->names[i]:NULL;
}

bool dsdt_device_name(char*name,const char*prefix,const char*shorter,size_t index){
	if(index>99)return false;
	if(index<10){
		memcpy(name,prefix,3);
		name[3]=(char)('0'+index);
	}else{
		memcpy(name,shorter,2);
		name[2]=(char)('0'+index/10);
		name[3]=(char)('0'+index%10);
	}
	name[4]=0;
	return true;
}

int acpi_dt_context_create(acpi_dt_context*context,const void*fdt,const acpi_dt_services*services){
	memset(context,0,sizeof(*context));
	if(!fdt||fdt_check_header(fdt))return EINVAL;
	int error=acpi_dt_index_build(fdt);
	if(error)return error;
	context->fdt=fdt;
	if(services)context->services=*services;
	acpi_namespace_init(&context->namespace);
	aml_bytes_init(&context->devices);
	aml_bytes_init(&context->system_init);
	if((error=acpi_dt_topology_read(fdt,&context->topology))){
		acpi_dt_error("the tree describes no cores");
		acpi_dt_context_destroy(context);
		return error;
	}
	context->has_console=!acpi_dt_find_console(fdt,&context->console);
	if(!context->has_console)acpi_dt_warn("the tree names no serial console");
	return 0;
}

void acpi_dt_context_destroy(acpi_dt_context*context){
	aml_bytes_free(&context->devices);
	aml_bytes_free(&context->system_init);
	acpi_namespace_free(&context->namespace);
	acpi_dt_topology_free(&context->topology);
	free(context->claims);
	free(context->resources);
	acpi_dt_index_release();
}

/* Real drivers take precedence over description-only fallbacks. */
static const driver_acpi_ops*driver_for(const void*fdt,int node,const acpi_dt_owner*owners,size_t count){
	int strings=fdt_stringlist_count(fdt,node,"compatible");
	for(unsigned only=0;only<2;only++)for(int c=0;c<strings;c++){
		const char*compatible=fdt_stringlist_get(fdt,node,"compatible",c,NULL);
		for(size_t i=0;i<count;i++){
			const acpi_dt_owner*owner=owners+i;
			if(!owner->matches||owner->describe_only!=(bool)only)continue;
			for(const of_match*match=owner->matches;match->compatible;match++){
				if(strcmp(match->compatible,compatible))continue;
				for(const driver_acpi_ops*ops=owner->ops;ops;ops=ops->dt_next)
					if(ops->dt_describe||ops->dt_end)return ops;
				return acpi_dt_legacy_for(fdt,node);
			}
		}
	}
	return acpi_dt_legacy_for(fdt,node);
}

int acpi_dt_next_owned(acpi_dt_context*context,const driver_acpi_ops*ops,int after){
	for(size_t i=0;i<context->claim_count;i++)
		if(context->claims[i].node>after&&context->claims[i].ops==ops)return context->claims[i].node;
	return -FDT_ERR_NOTFOUND;
}

int acpi_dt_next_matching(acpi_dt_context*context,const driver_acpi_ops*ops,int after){
	for(int node=fdt_next_node(context->fdt,after,NULL);node>=0;node=fdt_next_node(context->fdt,node,NULL))
		if(acpi_dt_is_enabled(context->fdt,node)&&driver_for(context->fdt,node,context->owners,context->owner_count)==ops)return node;
	return -FDT_ERR_NOTFOUND;
}

int acpi_dt_schedule_resource(acpi_dt_context*context,const acpi_dt_resource*resource){
	if(resource->owner_node<0||resource->node<0||!resource->describe)return EINVAL;
	for(size_t i=0;i<context->resource_count;i++)if(context->resources[i].node==resource->node)return 0;
	acpi_dt_resource*resources=realloc(context->resources,(context->resource_count+1)*sizeof(*resources));
	if(!resources)return context->devices.error=ENOMEM;
	context->resources=resources;
	resources[context->resource_count++]=*resource;
	return 0;
}

void acpi_dt_run_drivers(acpi_dt_context*context){
	const driver_acpi_ops**ops;
	acpi_dt_owner*owners;
	size_t count,owner_count;
	int error=acpi_dt_collect_ops(&ops,&count);
	if(error){
		context->devices.error=error;
		return;
	}
	if((error=acpi_dt_collect_owners(&owners,&owner_count))){
		free(ops);
		context->devices.error=error;
		return;
	}
	size_t*claimed=calloc(count?:1,sizeof(size_t));
	if(!claimed){
		free(ops);
		free(owners);
		context->devices.error=ENOMEM;
		return;
	}
	context->owners=owners;
	context->owner_count=owner_count;
	for(size_t i=0;i<count;i++)
		if(ops[i]->dt_prepare)ops[i]->dt_prepare(&context->devices,context);
	acpi_dt_common_begin(&context->devices,context);
	acpi_dt_cpu_begin(&context->devices,context);
	for(size_t i=0;i<count;i++)
		if(ops[i]->dt_begin)ops[i]->dt_begin(&context->devices,context);
	for(int node=fdt_next_node(context->fdt,-1,NULL);node>=0;node=fdt_next_node(context->fdt,node,NULL)){
		size_t index=0;
		if(!acpi_dt_is_enabled(context->fdt,node))continue;
		const driver_acpi_ops*driver=driver_for(context->fdt,node,owners,owner_count);
		if(driver){
			acpi_dt_claim*claims=realloc(context->claims,(context->claim_count+1)*sizeof(*claims));
			if(!claims){context->devices.error=ENOMEM;break;}
			context->claims=claims;
			claims[context->claim_count++]=(acpi_dt_claim){node,driver};
			while(index<count&&ops[index]!=driver)index++;
			if(index==count){context->devices.error=EINVAL;break;}
			if(driver->dt_describe)driver->dt_describe(&context->devices,context,node,claimed[index]);
			claimed[index]++;
		}
		for(size_t i=0;i<context->resource_count;i++){
			const acpi_dt_resource*resource=context->resources+i;
			if(resource->node==node)resource->describe(&context->devices,context,node,resource->index);
		}
	}
	for(size_t i=0;i<count;i++)
		if(ops[i]->dt_end)ops[i]->dt_end(&context->devices,context,claimed[i]);
	free(claimed);
	free(ops);
	free(owners);
	context->owners=NULL;
	context->owner_count=0;
	if(context->system_init.size)aml_gen_method(&context->devices,"_INI",0,false,&context->system_init);
}

int acpi_dt_build_dsdt(acpi_dt_context*context,aml_bytes*body){
	if(context->devices.error)return context->devices.error;
	aml_gen_scope(body,DSDT_SYSTEM_BUS,&context->devices);
	return body->error;
}
