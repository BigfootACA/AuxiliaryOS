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

static int stats_builder_reserve(stats_builder*builder,size_t extra){
	char*grown;
	size_t capacity;
	if(unlikely(!builder||builder->length==SIZE_MAX||extra>SIZE_MAX-builder->length-1U))return EOVERFLOW;
	if(builder->length+extra+1U<=builder->capacity)return 0;
	capacity=builder->capacity?:1024U;
	while(capacity<builder->length+extra+1U){
		if(capacity>SIZE_MAX/2U){
			capacity=builder->length+extra+1U;
			break;
		}
		capacity*=2U;
	}
	grown=realloc(builder->data,capacity);
	if(unlikely(!grown))return ENOMEM;
	builder->data=grown;
	builder->capacity=capacity;
	return 0;
}

static int stats_builder_append(stats_builder*builder,const char*format,...){
	char line[256];
	va_list args;
	int length,r;
	va_start(args,format);
	length=vsnprintf(line,sizeof(line),format,args);
	va_end(args);
	if(unlikely(length<0||(size_t)length>=sizeof(line)))return EOVERFLOW;
	if((r=stats_builder_reserve(builder,(size_t)length))!=0)return r;
	memcpy(builder->data+builder->length,line,(size_t)length);
	builder->length+=(size_t)length;
	builder->data[builder->length]=0;
	return 0;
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

static int stats_append_sleep(
	stats_builder*builder,const char*name,const uint8_t*base,size_t size,size_t offset,bool appended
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
		now=timer_read_tick();
		delta=now>=entered?now-entered:0;
		accumulated=delta>UINT64_MAX-accumulated?
			UINT64_MAX:accumulated+delta;
	}
	if(appended)votes=stats_read32(base,offset+STAT_CLIENT_VOTES_OFFSET);
	if((r=stats_builder_append(builder,"[%s]\n",name))!=0)return r;
	if((r=stats_builder_append(builder,"Count: %u\n",count))!=0)return r;
	if((r=stats_builder_append(builder,"Last Entered At: %"FMT_U64"\n",entered))!=0)return r;
	if((r=stats_builder_append(builder,"Last Exited At: %"FMT_U64"\n",exited))!=0)return r;
	if((r=stats_builder_append(builder,"Accumulated Duration: %"FMT_U64"\n",accumulated))!=0)return r;
	if(appended&&(r=stats_builder_append(builder,"Client Votes: 0x%08x\n",votes))!=0)return r;
	return stats_builder_append(builder,"\n");
}

static int stats_append_soc(qcom_stats*stats,stats_builder*builder){
	const qcom_stats_config*config=stats->config;
	size_t offset=config->stats_offset,stride;
	if(config->dynamic_offset){
		if(stats->offset_base){
			if(!stats_range_valid(stats->offset_size,0,sizeof(uint32_t)))return ERANGE;
			offset=stats_read32(stats->offset_base,0)&RPM_DYNAMIC_ADDR_MASK;
		}else{
			if(!stats_range_valid(stats->size,RPM_DYNAMIC_ADDR,sizeof(uint32_t)))return ERANGE;
			offset=stats_read32(stats->base,RPM_DYNAMIC_ADDR)&RPM_DYNAMIC_ADDR_MASK;
		}
	}
	stride=STAT_RECORD_SIZE+(config->appended?STAT_APPENDED_SIZE:0U);
	for(unsigned i=0;i<config->records;i++){
		char name[16];
		size_t at;
		int r;
		if(i>SIZE_MAX/stride||offset>SIZE_MAX-i*stride)return EOVERFLOW;
		at=offset+i*stride;
		if(!stats_range_valid(stats->size,at,stride))return ERANGE;
		stats_type_name(stats_read32(stats->base,at+STAT_TYPE_OFFSET),i,name);
		if((r=stats_append_sleep(builder,name,stats->base,stats->size,at,config->appended))!=0)return r;
	}
	return 0;
}

static int stats_append_subsystems(qcom_stats*stats,stats_builder*builder){
	if(!stats->config->subsystem_smem)return 0;
	for(unsigned i=0;i<ARRAY_SIZE(qcom_stats_subsystems);i++){
		const qcom_stats_subsystem*subsystem=&qcom_stats_subsystems[i];
		uint8_t*base;
		size_t size=0;
		int r;
		errno=0;
		base=qcom_smem_get(subsystem->pid,subsystem->item,&size);
		if(!base)continue;
		if(size<STAT_RECORD_SIZE)continue;
		if((r=stats_append_sleep(builder,subsystem->name,base,size,0,false))!=0)
			return r;
	}
	return 0;
}

static int stats_append_ddr(qcom_stats*stats,stats_builder*builder){
	size_t base=stats->config->ddr_stats_offset,entries_size;
	uint32_t count;
	int r;
	if(!base)return 0;
	if(!stats_range_valid(stats->size,base,DDR_STATS_ENTRIES_OFFSET))
		return ERANGE;
	if(stats_read32(stats->base,base+DDR_STATS_MAGIC_OFFSET)!=DDR_STATS_MAGIC)
		return 0;
	count=stats_read32(stats->base,base+DDR_STATS_COUNT_OFFSET);
	if(count>DDR_STATS_MAX_MODES)return EINVAL;
	entries_size=(size_t)count*DDR_STATS_ENTRY_SIZE;
	if(!stats_range_valid(stats->size,base+DDR_STATS_ENTRIES_OFFSET,entries_size))return ERANGE;
	if(stats->qmp_handle){
		r=qmp_send(stats->qmp_handle,"{class: ddr, action: freqsync}");
		if(r)return r;
	}
	for(unsigned i=0;i<count;i++){
		size_t at=base+DDR_STATS_ENTRIES_OFFSET+i*DDR_STATS_ENTRY_SIZE;
		uint32_t name=stats_read32(stats->base,at);
		uint32_t samples=stats_read32(stats->base,at+4U);
		uint64_t duration=stats_read64(stats->base,at+8U);
		unsigned type=(name>>8)&0xffU;
		if(type==0){
			r=stats_builder_append(
				builder,
				"DDR LPM 0x%02x: count %u, duration %"FMT_U64" ticks\n",
				name&0xffU,samples,duration
			);
		}else if(type==1){
			unsigned frequency=name>>16,plan=name&0x1fU;
			if(!samples||!frequency)continue;
			r=stats_builder_append(
				builder,
				"DDR %u MHz: CP %u, count %u, duration %"FMT_U64" ticks\n",
				frequency,plan,samples,duration
			);
		}else continue;
		if(r)return r;
	}
	if(count)
		return stats_builder_append(builder,"\n");
	return 0;
}

static int stats_build_snapshot(qcom_stats*stats,char**data,size_t*length){
	stats_builder builder={0};
	int r;
	if(unlikely(!stats||!data||!length))return EINVAL;
	if((r=stats_append_soc(stats,&builder))!=0)goto fail;
	if((r=stats_append_subsystems(stats,&builder))!=0)goto fail;
	if((r=stats_append_ddr(stats,&builder))!=0)goto fail;
	if(!builder.data){
		builder.data=zalloc(1);
		if(unlikely(!builder.data))return ENOMEM;
	}
	*data=builder.data;
	*length=builder.length;
	return 0;
fail:
	free(builder.data);
	return r;
}

static int stats_open(file*fo,void*data){
	qcom_stats*stats=data;
	qcom_stats_file*opened;
	uintn_t flags;
	int r=0;
	if(unlikely(!fo||!stats))return EINVAL;
	opened=zalloc(sizeof(*opened));
	if(unlikely(!opened))return ENOMEM;
	flags=spinlock_lock_irqsave(&stats->lock);
	if(!stats->ready||stats->removing)r=ENODEV;
	else if(stats->users==UINT_MAX)r=EOVERFLOW;
	else stats->users++;
	spinlock_unlock_irqrestore(&stats->lock,flags);
	if(r){
		free(opened);
		return r;
	}
	opened->stats=stats;
	if((r=stats_build_snapshot(stats,&opened->snapshot,&opened->length))!=0){
		flags=spinlock_lock_irqsave(&stats->lock);
		stats->users--;
		spinlock_unlock_irqrestore(&stats->lock,flags);
		free(opened);
		return r;
	}
	fo->private=opened;
	return 0;
}

static int stats_close(file*fo){
	qcom_stats_file*opened=fo?fo->private:NULL;
	uintn_t flags;
	if(!opened)return 0;
	flags=spinlock_lock_irqsave(&opened->stats->lock);
	if(opened->stats->users)opened->stats->users--;
	else WARN_ON(true);
	spinlock_unlock_irqrestore(&opened->stats->lock,flags);
	free(opened->snapshot);
	free(opened);
	fo->private=NULL;
	return 0;
}

static int stats_read(file*fo,void*buffer,size_t requested,size_t*done){
	qcom_stats_file*opened=fo?fo->private:NULL;
	size_t offset,count;
	int r;
	if(unlikely(!opened||!buffer||!done))return EBADF;
	*done=0;
	if((r=mutex_lock(&fo->pos_lock))!=0)return r;
	if(fo->pos<0){
		r=EINVAL;
		goto out;
	}
	offset=(size_t)fo->pos;
	if(offset>=opened->length){
		r=0;
		goto out;
	}
	count=MIN(requested,opened->length-offset);
	memcpy(buffer,opened->snapshot+offset,count);
	fo->pos+=(off_t)count;
	*done=count;
	r=0;
out:
	mutex_unlock(&fo->pos_lock);
	return r;
}

static int stats_set_pos(file*fo,off_t position){
	qcom_stats_file*opened=fo?fo->private:NULL;
	int r;
	if(unlikely(!opened))return EBADF;
	if((r=mutex_lock(&fo->pos_lock))!=0)return r;
	if(position<0||(uint64_t)position>opened->length)r=EINVAL;
	else{
		fo->pos=position;
		r=0;
	}
	mutex_unlock(&fo->pos_lock);
	return r;
}

static int stats_get_pos(file*fo,off_t*position){
	int r;
	if(unlikely(!fo||!fo->private||!position))return EBADF;
	if((r=mutex_lock(&fo->pos_lock))!=0)return r;
	*position=fo->pos;
	mutex_unlock(&fo->pos_lock);
	return 0;
}

static int stats_get_size(file*fo,size_t*size){
	qcom_stats_file*opened=fo?fo->private:NULL;
	if(unlikely(!opened||!size))return EBADF;
	*size=opened->length;
	return 0;
}

static const file_operations qcom_stats_fops={
	.open=stats_open,
	.close=stats_close,
	.read=stats_read,
	.set_pos=stats_set_pos,
	.get_pos=stats_get_pos,
	.get_size=stats_get_size,
};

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
	uintn_t flags;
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
	n=snprintf(stats->name,sizeof(stats->name),"qcom_stats/stats%u",stats->index);
	if(n<0||(size_t)n>=sizeof(stats->name)){
		r=EOVERFLOW;
		goto fail_index;
	}
	r=devfs_register(
		stats->name,FILE_CHAR,makedev(QCOM_STATS_CHAR_MAJOR,stats->index),
		S_IRUSR|S_IRGRP|S_IROTH,&qcom_stats_fops,stats
	);
	if(r)goto fail_index;
	stats->registered=true;
	flags=spinlock_lock_irqsave(&stats->lock);
	stats->ready=true;
	spinlock_unlock_irqrestore(&stats->lock,flags);
	dev_info(dev,"sleep statistics exposed as /dev/%s",stats->name);
	return 0;
fail_index:
	stats_release_index(stats->index);
	stats->index_reserved=false;
fail_qmp:
	qmp_put(stats->qmp_handle);
	stats->qmp_handle=NULL;
	return r;
}
