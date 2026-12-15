/* SPDX-License-Identifier: GPL-2.0-only */
/* Qualcomm RPM/RPMh sleep statistics, adapted from Linux mainline. */

#define TAG "qcom-stats"
#include"qcom-stats.h"

static const qcom_stats_subsystem qcom_stats_subsystems[]={
	{
		.name="modem",
		.item=605,
		.pid=1,
	},
	{
		.name="wpss",
		.item=605,
		.pid=13,
	},
	{
		.name="adsp",
		.item=606,
		.pid=2,
	},
	{
		.name="cdsp",
		.item=607,
		.pid=5,
	},
	{
		.name="cdsp1",
		.item=607,
		.pid=12,
	},
	{
		.name="gpdsp0",
		.item=607,
		.pid=17,
	},
	{
		.name="gpdsp1",
		.item=607,
		.pid=18,
	},
	{
		.name="slpi",
		.item=608,
		.pid=3,
	},
	{
		.name="gpu",
		.item=609,
		.pid=0,
	},
	{
		.name="display",
		.item=610,
		.pid=0,
	},
	{
		.name="adsp_island",
		.item=613,
		.pid=2,
	},
	{
		.name="slpi_island",
		.item=613,
		.pid=3,
	},
	{
		.name="apss",
		.item=631,
		.pid=QCOM_SMEM_HOST_ANY,
	},
};

const qcom_stats_config rpm_dynamic_config={
	.stats_offset=0,
	.records=2,
	.appended=true,
	.dynamic_offset=true,
};
const qcom_stats_config rpm_dba0_config={
	.stats_offset=0xdba0,
	.records=2,
	.appended=true,
};
const qcom_stats_config rpmh_sdm845_config={
	.stats_offset=0x48,
	.records=2,
	.subsystem_smem=true,
};
const qcom_stats_config rpmh_config={
	.stats_offset=0x48,
	.ddr_stats_offset=0xb8,
	.records=3,
	.subsystem_smem=true,
};

static spinlock qcom_stats_registry_lock=spinlock_initiator;
static uint64_t qcom_stats_indices;

static bool stats_range_valid(size_t size,size_t offset,size_t length){
	return offset<=size&&length<=size-offset;
}

static uint32_t stats_read32(const uint8_t*base,size_t offset){
	return mmio_read32((void*)(base+offset));
}

static uint64_t stats_read64(const uint8_t*base,size_t offset){
	return (uint64_t)stats_read32(base,offset)|
		((uint64_t)stats_read32(base,offset+4U)<<32);
}

static int stats_write_u64(ipcbus_writer*w,uint64_t value){
	return ipcbus_write_int(w,value>INT64_MAX?INT64_MAX:(int64_t)value);
}

static void stats_type_name(uint32_t type,unsigned record,char name[16]){
	size_t start=0,end=4;
	for(unsigned i=0;i<4;i++){
		unsigned value=(type>>(i*8U))&0xffU;
		name[i]=(value>=0x21U&&value<=0x7eU)?(char)value:' ';
	}
	while(start<end&&name[start]==' ')start++;
	while(end>start&&name[end-1U]==' ')end--;
	if(start==end){
		(void)snprintf(name,16,"record%u",record);
		return;
	}
	if(start)memmove(name,name+start,end-start);
	name[end-start]=0;
}

static int stats_write_sleep(
	ipcbus_writer*w,const char*name,const uint8_t*base,size_t size,
	size_t offset,bool appended
){
	uint64_t entered,exited,accumulated,delta,now;
	uint32_t count,votes=0;
	size_t required=STAT_RECORD_SIZE+(appended?STAT_APPENDED_SIZE:0U);
	int r;
	if(!stats_range_valid(size,offset,required))return ERANGE;
	count=stats_read32(base,offset+STAT_COUNT_OFFSET);
	entered=stats_read64(base,offset+STAT_LAST_ENTERED_OFFSET);
	exited=stats_read64(base,offset+STAT_LAST_EXITED_OFFSET);
	accumulated=stats_read64(base,offset+STAT_ACCUMULATED_OFFSET);
	if(entered>exited){
		now=clocksource_read_counter();
		delta=now>=entered?now-entered:0;
		accumulated=delta>UINT64_MAX-accumulated?
			UINT64_MAX:accumulated+delta;
	}
	if(appended)votes=stats_read32(base,offset+STAT_CLIENT_VOTES_OFFSET);
	if((r=ipcbus_write_map_begin(w))!=0)return r;
	if((r=ipcbus_write_key(w,"name"))!=0)return r;
	if((r=ipcbus_write_string(w,name))!=0)return r;
	if((r=ipcbus_write_key(w,"count"))!=0)return r;
	if((r=ipcbus_write_int(w,count))!=0)return r;
	if((r=ipcbus_write_key(w,"last_entered"))!=0)return r;
	if((r=stats_write_u64(w,entered))!=0)return r;
	if((r=ipcbus_write_key(w,"last_exited"))!=0)return r;
	if((r=stats_write_u64(w,exited))!=0)return r;
	if((r=ipcbus_write_key(w,"accumulated"))!=0)return r;
	if((r=stats_write_u64(w,accumulated))!=0)return r;
	if(appended){
		if((r=ipcbus_write_key(w,"client_votes"))!=0)return r;
		if((r=ipcbus_write_int(w,votes))!=0)return r;
	}
	return ipcbus_write_map_end(w);
}

static int stats_write_soc(qcom_stats*stats,ipcbus_writer*w){
	const qcom_stats_config*config=stats->config;
	size_t offset=config->stats_offset,stride;
	int r;
	if(config->dynamic_offset){
		if(stats->offset_base){
			if(!stats_range_valid(stats->offset_size,0,sizeof(uint32_t)))return ERANGE;
			offset=stats_read32(stats->offset_base,0)&RPM_DYNAMIC_ADDR_MASK;
		}else{
			if(!stats_range_valid(stats->size,RPM_DYNAMIC_ADDR,sizeof(uint32_t)))return ERANGE;
			offset=stats_read32(stats->base,RPM_DYNAMIC_ADDR)&RPM_DYNAMIC_ADDR_MASK;
		}
	}
	if((r=ipcbus_write_array_begin(w))!=0)return r;
	stride=STAT_RECORD_SIZE+(config->appended?STAT_APPENDED_SIZE:0U);
	for(unsigned i=0;i<config->records;i++){
		char name[16];
		size_t at;
		if(i>SIZE_MAX/stride||offset>SIZE_MAX-i*stride)return EOVERFLOW;
		at=offset+i*stride;
		if(!stats_range_valid(stats->size,at,stride))return ERANGE;
		stats_type_name(stats_read32(stats->base,at+STAT_TYPE_OFFSET),i,name);
		if((r=stats_write_sleep(w,name,stats->base,stats->size,at,config->appended))!=0)
			return r;
	}
	return ipcbus_write_array_end(w);
}

static int stats_write_subsystems(qcom_stats*stats,ipcbus_writer*w){
	int r;
	if((r=ipcbus_write_map_begin(w))!=0)return r;
	if(stats->config->subsystem_smem)for(unsigned i=0;i<ARRAY_SIZE(qcom_stats_subsystems);i++){
		const qcom_stats_subsystem*subsystem=&qcom_stats_subsystems[i];
		uint8_t*base;
		size_t size=0;
		errno=0;
		base=qcom_smem_get(subsystem->pid,subsystem->item,&size);
		if(!base||size<STAT_RECORD_SIZE)continue;
		if((r=ipcbus_write_key(w,subsystem->name))!=0)return r;
		if((r=stats_write_sleep(w,subsystem->name,base,size,0,false))!=0)
			return r;
	}
	return ipcbus_write_map_end(w);
}

static int stats_write_ddr(qcom_stats*stats,ipcbus_writer*w){
	size_t base=stats->config->ddr_stats_offset,entries_size;
	uint32_t count;
	int r;
	if((r=ipcbus_write_array_begin(w))!=0)return r;
	if(!base)return ipcbus_write_array_end(w);
	if(!stats_range_valid(stats->size,base,DDR_STATS_ENTRIES_OFFSET))
		return ERANGE;
	if(stats_read32(stats->base,base+DDR_STATS_MAGIC_OFFSET)!=DDR_STATS_MAGIC)
		return ipcbus_write_array_end(w);
	count=stats_read32(stats->base,base+DDR_STATS_COUNT_OFFSET);
	if(count>DDR_STATS_MAX_MODES)return EINVAL;
	entries_size=(size_t)count*DDR_STATS_ENTRY_SIZE;
	if(!stats_range_valid(stats->size,base+DDR_STATS_ENTRIES_OFFSET,entries_size))
		return ERANGE;
	if(stats->qmp_handle&&(r=qmp_send(stats->qmp_handle,"{class: ddr, action: freqsync}")))
		return r;
	for(unsigned i=0;i<count;i++){
		size_t at=base+DDR_STATS_ENTRIES_OFFSET+i*DDR_STATS_ENTRY_SIZE;
		uint32_t name=stats_read32(stats->base,at);
		uint32_t samples=stats_read32(stats->base,at+4U);
		uint64_t duration=stats_read64(stats->base,at+8U);
		unsigned type=(name>>8)&0xffU;
		if(type>1U)continue;
		if(type==1U&&(!samples||!(name>>16)))continue;
		if((r=ipcbus_write_map_begin(w))!=0)return r;
		if((r=ipcbus_write_key(w,"type"))!=0)return r;
		if((r=ipcbus_write_string(w,type?"frequency":"lpm"))!=0)return r;
		if(type==0U){
			if((r=ipcbus_write_key(w,"lpm"))!=0)return r;
			if((r=ipcbus_write_int(w,name&0xffU))!=0)return r;
		}else{
			if((r=ipcbus_write_key(w,"frequency"))!=0)return r;
			if((r=ipcbus_write_int(w,name>>16))!=0)return r;
			if((r=ipcbus_write_key(w,"plan"))!=0)return r;
			if((r=ipcbus_write_int(w,name&0x1fU))!=0)return r;
		}
		if((r=ipcbus_write_key(w,"count"))!=0)return r;
		if((r=ipcbus_write_int(w,samples))!=0)return r;
		if((r=ipcbus_write_key(w,"duration"))!=0)return r;
		if((r=stats_write_u64(w,duration))!=0)return r;
		if((r=ipcbus_write_map_end(w))!=0)return r;
	}
	return ipcbus_write_array_end(w);
}

int qcom_stats_read_field(qcom_stats*stats,qcom_stats_field field,ipcbus_writer*w){
	int r;
	if(unlikely(!stats||!stats->config||!w))return EINVAL;
	switch(field){
		case QCOM_STATS_FIELD_INFO:
			if((r=ipcbus_write_map_begin(w))!=0)return r;
			if((r=ipcbus_write_key(w,"version"))!=0)return r;
			if((r=ipcbus_write_int(w,1))!=0)return r;
			if((r=ipcbus_write_key(w,"index"))!=0)return r;
			if((r=ipcbus_write_int(w,stats->index))!=0)return r;
			if((r=ipcbus_write_key(w,"records"))!=0)return r;
			if((r=ipcbus_write_int(w,stats->config->records))!=0)return r;
			if((r=ipcbus_write_key(w,"appended"))!=0)return r;
			if((r=ipcbus_write_bool(w,stats->config->appended))!=0)return r;
			if((r=ipcbus_write_key(w,"dynamic_offset"))!=0)return r;
			if((r=ipcbus_write_bool(w,stats->config->dynamic_offset))!=0)return r;
			if((r=ipcbus_write_key(w,"subsystems"))!=0)return r;
			if((r=ipcbus_write_bool(w,stats->config->subsystem_smem))!=0)return r;
			if((r=ipcbus_write_key(w,"ddr"))!=0)return r;
			if((r=ipcbus_write_bool(w,!!stats->config->ddr_stats_offset))!=0)return r;
			return ipcbus_write_map_end(w);
		case QCOM_STATS_FIELD_SOC:
			return stats_write_soc(stats,w);
		case QCOM_STATS_FIELD_SUBSYSTEMS:
			return stats_write_subsystems(stats,w);
		case QCOM_STATS_FIELD_DDR:
			return stats_write_ddr(stats,w);
		default:
			return EINVAL;
	}
}

static int stats_info_read(ipcbus_writer*w,const ipcbus_kread*read,void*data){
	(void)read;
	return qcom_stats_read_field(data,QCOM_STATS_FIELD_INFO,w);
}

static int stats_soc_read(ipcbus_writer*w,const ipcbus_kread*read,void*data){
	(void)read;
	return qcom_stats_read_field(data,QCOM_STATS_FIELD_SOC,w);
}

static int stats_subsystems_read(ipcbus_writer*w,const ipcbus_kread*read,void*data){
	(void)read;
	return qcom_stats_read_field(data,QCOM_STATS_FIELD_SUBSYSTEMS,w);
}

static int stats_ddr_read(ipcbus_writer*w,const ipcbus_kread*read,void*data){
	(void)read;
	return qcom_stats_read_field(data,QCOM_STATS_FIELD_DDR,w);
}

void qcom_stats_destroy_properties(qcom_stats*stats){
	if(!stats)return;
	ipcbus_kproperty_destroy(stats->info);
	ipcbus_kproperty_destroy(stats->soc);
	ipcbus_kproperty_destroy(stats->subsystems);
	ipcbus_kproperty_destroy(stats->ddr);
	stats->info=NULL;
	stats->soc=NULL;
	stats->subsystems=NULL;
	stats->ddr=NULL;
}

static int stats_create_properties(qcom_stats*stats){
	int r;
	if((r=ipcbus_kproperty_create_lazy(stats->path,"Info",
		IPCBUS_PROP_READONLY,0444,NULL,stats_info_read,stats,&stats->info))!=0)
		return r;
	if((r=ipcbus_kproperty_create_lazy(stats->path,"Soc",
		IPCBUS_PROP_READONLY,0444,NULL,stats_soc_read,stats,&stats->soc))!=0)
		return r;
	if((r=ipcbus_kproperty_create_lazy(stats->path,"Subsystems",
		IPCBUS_PROP_READONLY,0444,NULL,stats_subsystems_read,stats,
		&stats->subsystems))!=0)
		return r;
	return ipcbus_kproperty_create_lazy(stats->path,"Ddr",
		IPCBUS_PROP_READONLY,0444,NULL,stats_ddr_read,stats,&stats->ddr);
}

static int stats_reserve_index(unsigned*index){
	uintn_t flags;
	if(unlikely(!index))return EINVAL;
	flags=spinlock_lock_irqsave(&qcom_stats_registry_lock);
	for(unsigned i=0;i<QCOM_STATS_MAX_DEVICES;i++)if(!(qcom_stats_indices&BIT(i))){
		qcom_stats_indices|=BIT(i);
		*index=i;
		spinlock_unlock_irqrestore(&qcom_stats_registry_lock,flags);
		return 0;
	}
	spinlock_unlock_irqrestore(&qcom_stats_registry_lock,flags);
	return ENOSPC;
}

void stats_release_index(unsigned index){
	uintn_t flags=spinlock_lock_irqsave(&qcom_stats_registry_lock);
	if(index<QCOM_STATS_MAX_DEVICES)qcom_stats_indices&=~BIT(index);
	spinlock_unlock_irqrestore(&qcom_stats_registry_lock,flags);
}

static bool stats_has_qmp(device*dev){
	fdt tree=dev?of_node_get_fdt(&dev->of):NULL;
	return tree&&fdt_getprop(tree,dev->of.node,"qcom,qmp",NULL);
}

static device_mem*stats_nth_resource(device*dev,unsigned index){
	device_mem*resource=dev?dev->res:NULL;
	while(resource&&index--)resource=resource->next;
	return resource;
}

static device_mem*stats_named_resource(device*dev,const char*name){
	fdt tree=dev?of_node_get_fdt(&dev->of):NULL;
	int index;
	if(!tree||!name)return NULL;
	index=fdt_stringlist_search(tree,dev->of.node,"reg-names",name);
	return index>=0?stats_nth_resource(dev,(unsigned)index):NULL;
}

int qcom_stats_probe(device*dev){
	qcom_stats*stats=dev?dev->data:NULL;
	const qcom_stats_config*config=dev&&dev->of.match?
		dev->of.match->data:NULL;
	device_mem*base_resource,*offset_resource;
	fdt tree=dev?of_node_get_fdt(&dev->of):NULL;
	int n,r;
	if(unlikely(!dev||!stats||!config||!tree||!dev->res))return EINVAL;
	base_resource=stats_named_resource(dev,"phys_addr_base");
	if(!base_resource){
		if(fdt_getprop(tree,dev->of.node,"reg-names",NULL))return EINVAL;
		base_resource=dev->res;
	}
	offset_resource=stats_named_resource(dev,"offset_addr");
	if(!base_resource->base||!base_resource->length||base_resource->length>SIZE_MAX)return EINVAL;
	if(
		offset_resource&&(
			!config->dynamic_offset||!offset_resource->base||
			offset_resource->length<sizeof(uint32_t)||offset_resource->length>SIZE_MAX
		)
	)return EINVAL;
	memzero(stats,sizeof(*stats));
	spinlock_init(&stats->lock);
	stats->dev=dev;
	stats->config=config;
	stats->base=(uint8_t*)(uintptr_t)base_resource->base;
	stats->size=(size_t)base_resource->length;
	if(offset_resource){
		stats->offset_base=(uint8_t*)(uintptr_t)offset_resource->base;
		stats->offset_size=(size_t)offset_resource->length;
	}
	if(stats_has_qmp(dev)){
		errno=0;
		stats->qmp_handle=qmp_get(dev);
		if(!stats->qmp_handle)return errno?:EPROBE_DEFER;
	}
	if((r=stats_reserve_index(&stats->index))!=0)goto fail_qmp;
	stats->index_reserved=true;
	n=snprintf(stats->path,sizeof(stats->path),"/kernel/soc/qcom/stats/%u",stats->index);
	if(n<0||(size_t)n>=sizeof(stats->path)){
		r=EOVERFLOW;
		goto fail_index;
	}
	if((r=stats_create_properties(stats))!=0)goto fail_props;
	dev_info(dev,"sleep statistics exposed at %s",stats->path);
	return 0;
fail_props:
	qcom_stats_destroy_properties(stats);
fail_index:
	stats_release_index(stats->index);
	stats->index_reserved=false;
fail_qmp:
	qmp_put(stats->qmp_handle);
	stats->qmp_handle=NULL;
	return r;
}
