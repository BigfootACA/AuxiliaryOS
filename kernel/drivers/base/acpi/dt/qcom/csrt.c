/* SPDX-License-Identifier: LGPL-3.0-or-later */

#include"csrt.h"
#include<stdlib.h>

#define CSRT_WDOG_GROUP_REVISION 0
#define CSRT_SOCD_GROUP_REVISION 1
#define CSRT_HEADER 36U

static const csrt_platform*const platforms[]={&acpi_csrt_sm8750};

/* Every writer runs twice: without a table to measure, then to fill it. */
static size_t put(uint8_t*table,size_t offset,const void*data,size_t size){
	if(table&&data&&size)memcpy(table+offset,data,size);
	return offset+size;
}

static size_t put_buffer(uint8_t*table,size_t offset,const socd_buffer*buffer){
	if(table&&buffer->size)table[offset]=buffer->first;
	return offset+buffer->size;
}

static const csrt_platform*find_platform(const void*fdt){
	for(size_t i=0;i<ARRAY_SIZE(platforms);i++)if(acpi_dt_is_compatible(fdt,0,platforms[i]->soc))return platforms[i];
	return NULL;
}

static const acpi_dt_smmu*find_smmu(const acpi_dt_context*context,const socd_smmu*smmu){
	for(size_t i=0;i<context->smmus.count;i++){
		const acpi_dt_smmu*entry=context->smmus.entries+i;
		if(!acpi_dt_is_compatible(context->fdt,entry->node,smmu->compatible))continue;
		if(smmu->exclude&&acpi_dt_is_compatible(context->fdt,entry->node,smmu->exclude))continue;
		return entry;
	}
	return NULL;
}

static int iommu_cells(const acpi_dt_context*context,uint32_t phandle){
	uint64_t cells;
	int node=acpi_dt_node_by_phandle(context->fdt,phandle);
	if(node<0||acpi_dt_get_integer(context->fdt,node,"#iommu-cells",&cells))return -1;
	return (int)cells;
}

static bool sid_mapped(const socd_smmu*smmu,uint32_t sid){
	for(size_t i=0;i<smmu->sid_count;i++)
		if(sid>=smmu->sids[i].sid_base&&sid<(uint32_t)smmu->sids[i].sid_base+smmu->sids[i].count)return true;
	return false;
}

/* Warns about stream IDs the tree uses that the SoC data leaves unmapped. */
static void check_sids(const acpi_dt_context*context,const socd_smmu*smmu,const acpi_dt_smmu*dt){
	for(int node=fdt_next_node(context->fdt,-1,NULL);node>=0;node=fdt_next_node(context->fdt,node,NULL)){
		int length,width;
		const uint32_t*cells=fdt_getprop(context->fdt,node,"iommus",&length);
		if(!cells||!acpi_dt_is_enabled(context->fdt,node))continue;
		int count=length/(int)sizeof(uint32_t);
		for(int i=0;i<count;i+=1+width){
			width=iommu_cells(context,fdt32_to_cpu(cells[i]));
			if(width<1||i+width>=count)break;
			if(fdt32_to_cpu(cells[i])!=dt->phandle)continue;
			uint32_t sid=fdt32_to_cpu(cells[i+1]);
			if(!sid_mapped(smmu,sid))acpi_dt_info(
				"%s uses SID 0x%x, which the SOC data of %s does not map",
				fdt_get_name(context->fdt,node,NULL),sid,fdt_get_name(context->fdt,dt->node,NULL)
			);
		}
	}
}

static size_t put_smmu(uint8_t*table,size_t offset,const socd_smmu*smmu,uint64_t base){
	socd_smmu_node node=smmu->node;
	size_t start=offset;
	node.base=base;
	node.impl_register_count=(uint32_t)smmu->impl_register_count;
	node.impl_register_size=sizeof(socd_impl_register);
	node.impl_register_offset=smmu->impl_register_count?sizeof(node):0;
	node.sid_capacity=smmu->node.sid_capacity>smmu->sid_count?smmu->node.sid_capacity:(uint32_t)smmu->sid_count;
	node.sid_size=sizeof(socd_sid_mapping);
	node.sid_count=(uint32_t)smmu->sid_count;
	node.sid_offset=(uint32_t)(sizeof(node)+smmu->impl_register_count*sizeof(socd_impl_register));
	node.length=node.sid_offset+node.sid_capacity*(uint32_t)sizeof(socd_sid_mapping);
	offset=put(table,offset,&node,sizeof(node));
	offset=put(table,offset,smmu->impl_registers,smmu->impl_register_count*sizeof(socd_impl_register));
	put(table,offset,smmu->sids,smmu->sid_count*sizeof(socd_sid_mapping));
	return start+node.length;
}

static size_t put_smmu_v3(uint8_t*table,size_t offset,const socd_smmuv3*smmu){
	socd_smmuv3_node node=smmu->node;
	node.sid_size=sizeof(socd_smmuv3_mapping);
	node.sid_count=(uint32_t)smmu->sid_count;
	node.sid_offset=sizeof(node);
	node.length=(uint32_t)(sizeof(node)+smmu->sid_count*sizeof(socd_smmuv3_mapping));
	offset=put(table,offset,&node,sizeof(node));
	return put(table,offset,smmu->sids,smmu->sid_count*sizeof(socd_smmuv3_mapping));
}

/* Places @count items after the extension and returns where its fields go. */
static size_t put_array(uint8_t*table,size_t start,size_t offset,const void*data,size_t count,size_t size,uint32_t field[3]){
	field[0]=(uint32_t)count;
	field[1]=(uint32_t)size;
	field[2]=count?(uint32_t)(offset-start):0;
	return put(table,offset,data,count*size);
}

static size_t put_sk(uint8_t*table,size_t offset,const socd_sk*sk){
	socd_sk_extension ext;
	uint32_t field[3];
	size_t start=offset;
	memset(&ext,0,sizeof(ext));
	ext.revision=sk->revision;
	ext.id=sk->id;
	offset+=sizeof(ext);
	offset=put_array(table,start,offset,sk->handled,sk->handled_count,4,field);
	ext.handled_count=field[0],ext.handled_size=field[1],ext.handled_offset=field[2];
	offset=put_array(table,start,offset,sk->originated,sk->originated_count,4,field);
	ext.originated_count=field[0],ext.originated_size=field[1],ext.originated_offset=field[2];
	offset=put_array(table,start,offset,sk->ranges,sk->range_count,sizeof(socd_address_range),field);
	ext.range_count=field[0],ext.range_size=field[1],ext.range_offset=field[2];
	offset=put_array(table,start,offset,sk->domains,sk->domain_count,4,field);
	ext.domain_count=field[0],ext.domain_size=field[1],ext.domain_offset=field[2];
	ext.q6_debug_size=sk->q6_debug.size;
	ext.q6_debug_offset=sk->q6_debug.size?(uint32_t)(offset-start):0;
	offset=put_buffer(table,offset,&sk->q6_debug);
	ext.qhee_sk_data_size=sk->qhee_sk_data.size;
	ext.qhee_sk_data_offset=sk->qhee_sk_data.size?(uint32_t)(offset-start):0;
	offset=put_buffer(table,offset,&sk->qhee_sk_data);
	ext.length=(uint32_t)(offset-start);
	put(table,start,&ext,sizeof(ext));
	return offset;
}

static size_t put_socd(const acpi_dt_context*context,const csrt_platform*platform,uint8_t*table,size_t offset){
	socd_header header;
	size_t start=offset;
	memset(&header,0,sizeof(header));
	header.header.type=CSRT_RD_TYPE_SOCD;
	header.header.subtype=CSRT_RD_SUBTYPE_SOCD;
	header.header.uid=CSRT_SOCD_UID;
	header.revision=platform->socd_revision;
	offset+=sizeof(header);
	header.smmu_offset=(uint32_t)(offset-start);
	for(size_t i=0;i<platform->smmu_count;i++){
		const acpi_dt_smmu*dt=find_smmu(context,platform->smmus+i);
		if(!dt){
			if(!table)acpi_dt_warn("the tree has no %s SMMU; its SOC data is left out",platform->smmus[i].compatible);
			continue;
		}
		if(!table)check_sids(context,platform->smmus+i,dt);
		offset=put_smmu(table,offset,platform->smmus+i,dt->base);
		header.smmu_count++;
	}
	header.smmu_v3_offset=(uint32_t)(offset-start);
	header.smmu_v3_count=(uint32_t)platform->smmu_v3_count;
	for(size_t i=0;i<platform->smmu_v3_count;i++)offset=put_smmu_v3(table,offset,platform->smmu_v3s+i);
	header.vm_config_offset=(uint32_t)(offset-start);
	header.vm_config_count=(uint32_t)platform->vm_config_count;
	for(size_t i=0;i<platform->vm_config_count;i++){
		socd_vm_config config=platform->vm_configs[i];
		config.length=sizeof(config);
		offset=put(table,offset,&config,sizeof(config));
	}
	header.assign_rules_offset=(uint32_t)(offset-start);
	header.assign_rules_length=platform->assign_rules.size;
	offset=put_buffer(table,offset,&platform->assign_rules);
	header.smc_offset=(uint32_t)(offset-start);
	header.smc_count=(uint32_t)platform->smc_handler_count;
	for(size_t i=0;i<platform->smc_handler_count;i++){
		socd_smc_handler smc=platform->smc_handlers[i];
		smc.length=sizeof(smc);
		offset=put(table,offset,&smc,sizeof(smc));
	}
	header.sk_extension_offset=(uint32_t)(offset-start);
	header.sk_extension_count=(uint32_t)platform->sk_extension_count;
	for(size_t i=0;i<platform->sk_extension_count;i++)offset=put_sk(table,offset,platform->sk_extensions+i);
	header.access_control_offset=(uint32_t)(offset-start);
	header.access_control_length=platform->access_control.size;
	offset=put_buffer(table,offset,&platform->access_control);
	header.header.length=(uint32_t)(offset-start);
	put(table,start,&header,sizeof(header));
	return offset;
}

static bool read_watchdog(const acpi_dt_context*context,const csrt_platform*platform,csrt_wdog_timer*wdog){
	uint64_t base;
	uint32_t gsi;
	memset(wdog,0,sizeof(*wdog));
	wdog->header.length=sizeof(*wdog);
	wdog->header.type=CSRT_RD_TYPE_TIMER;
	wdog->header.uid=CSRT_WDOG_UID;
	wdog->timer_type=CSRT_TIMER_QWDOG;
	wdog->base=platform->watchdog.base;
	wdog->frequency=platform->watchdog.frequency;
	wdog->gsi=platform->watchdog.gsi;
	int node=platform->watchdog.compatible?acpi_dt_find_compatible(context->fdt,platform->watchdog.compatible):-1;
	if(node>=0){
		if(!acpi_dt_get_reg(context->fdt,node,0,&base,NULL))wdog->base=base;
		if(!acpi_dt_get_interrupt(context->fdt,node,0,&gsi,NULL))wdog->gsi=gsi;
	}
	return wdog->base!=0;
}

static size_t put_group(uint8_t*table,size_t start,size_t end,uint16_t device,uint16_t revision){
	csrt_group_header group;
	memset(&group,0,sizeof(group));
	group.length=(uint32_t)(end-start);
	group.vendor=CSRT_VENDOR_QCOM;
	group.device=device;
	group.revision=revision;
	put(table,start,&group,sizeof(group));
	return end;
}

static size_t build(const acpi_dt_context*context,const csrt_platform*platform,uint8_t*table){
	csrt_wdog_timer wdog;
	size_t start,offset=CSRT_HEADER;
	if(read_watchdog(context,platform,&wdog)){
		start=offset;
		offset=put(table,start+sizeof(csrt_group_header),&wdog,sizeof(wdog));
		offset=put_group(table,start,offset,CSRT_DEVICE_WDOG,CSRT_WDOG_GROUP_REVISION);
	}
	start=offset;
	offset=put_socd(context,platform,table,start+sizeof(csrt_group_header));
	return put_group(table,start,offset,CSRT_DEVICE_SOCD,CSRT_SOCD_GROUP_REVISION);
}

int acpi_dt_build_csrt(acpi_dt_context*context,acpi_dt_table*table){
	const csrt_platform*platform=find_platform(context->fdt);
	if(!platform)return ENODEV;
	size_t length=build(context,platform,NULL);
	uint8_t*bytes=calloc(1,length);
	if(!bytes)return ENOMEM;
	if(build(context,platform,bytes)!=length){
		free(bytes);
		return EIO;
	}
	memmove(bytes,bytes+CSRT_HEADER,length-CSRT_HEADER);
	memcpy(table->signature,"CSRT",4);
	table->revision=CSRT_REVISION;
	table->data=bytes;
	table->size=length-CSRT_HEADER;
	return 0;
}
