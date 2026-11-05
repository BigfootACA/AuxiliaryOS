/* SPDX-License-Identifier: GPL-2.0-only */
/* Qualcomm SMSM shared-memory layout, transports, and state updates. */

#define TAG "qcom-smsm"
#include"qcom-smsm.h"

typedef struct __attribute__((packed)) smsm_size_info{
	uint8_t num_hosts[4];
	uint8_t num_entries[4];
	uint8_t reserved0[4];
	uint8_t reserved1[4];
}smsm_size_info;

static_assert(sizeof(smsm_size_info)==16,"SMSM size info layout");

uint32_t smsm_read_le32(const void*pointer){
	const uint8_t*p=pointer;
	return (uint32_t)mmio_read8((void*)(p+0))|
		((uint32_t)mmio_read8((void*)(p+1))<<8)|
		((uint32_t)mmio_read8((void*)(p+2))<<16)|
		((uint32_t)mmio_read8((void*)(p+3))<<24);
}

void smsm_write_le32(void*pointer,uint32_t value){
	uint8_t*p=pointer;
	mmio_write8(p+0,(uint8_t)value);
	mmio_write8(p+1,(uint8_t)(value>>8));
	mmio_write8(p+2,(uint8_t)(value>>16));
	mmio_write8(p+3,(uint8_t)(value>>24));
}

int smsm_read_layout(qcom_smsm*smsm){
	smsm_size_info*info;
	size_t size=0;
	int r;
	if(unlikely(!smsm))return EINVAL;
	info=qcom_smem_get(QCOM_SMEM_HOST_ANY,SMSM_SIZE_INFO_ITEM,&size);
	if(!info){
		r=errno?:ENXIO;
		if(r!=ENOENT&&r!=ENXIO)return r;
		smsm->num_entries=SMSM_DEFAULT_NUM_ENTRIES;
		smsm->num_hosts=SMSM_DEFAULT_NUM_HOSTS;
		dev_warn(smsm->dev,"no SMSM size info, using defaults");
		return 0;
	}
	if(size!=sizeof(*info))return EINVAL;
	smsm->num_hosts=smsm_read_le32(info->num_hosts);
	smsm->num_entries=smsm_read_le32(info->num_entries);
	if(!smsm->num_hosts||!smsm->num_entries)return EINVAL;
	dev_dbg(smsm->dev,"SMSM layout has %u entries and %u hosts",smsm->num_entries,smsm->num_hosts);
	return 0;
}

int smsm_allocate_context(qcom_smsm*smsm){
	if(unlikely(!smsm||!smsm->num_entries||!smsm->num_hosts))return EINVAL;
	if((size_t)smsm->num_entries>SIZE_MAX/sizeof(*smsm->entries)||
		(size_t)smsm->num_hosts>SIZE_MAX/sizeof(*smsm->hosts))return EOVERFLOW;
	smsm->entries=zalloc((size_t)smsm->num_entries*sizeof(*smsm->entries));
	if(!smsm->entries)return ENOMEM;
	smsm->hosts=zalloc((size_t)smsm->num_hosts*sizeof(*smsm->hosts));
	if(!smsm->hosts){
		free(smsm->entries);
		smsm->entries=NULL;
		return ENOMEM;
	}
	return 0;
}

static int smsm_parse_mbox(qcom_smsm*smsm,unsigned host_id,bool*found){
	of_phandle_args args;
	smsm_host*host=&smsm->hosts[host_id];
	int r;
	*found=false;
	if(!fdt_getprop(smsm->tree,smsm->dev->of.node,"mboxes",NULL))return 0;
	r=of_parse_phandle_with_args(&smsm->dev->of,"mboxes","#mbox-cells",(int)host_id,&args);
	if(r!=0)return 0;
	*found=true;
	host->mbox_chan=mbox_request_channel_by_index(smsm->dev,&smsm->mbox_client,host_id);
	return host->mbox_chan?0:EPROBE_DEFER;
}

static int smsm_parse_ipc(qcom_smsm*smsm,unsigned host_id){
	of_phandle_args args;
	smsm_host*host=&smsm->hosts[host_id];
	char property[24];
	int length,r;
	length=snprintf(property,sizeof(property),"qcom,ipc-%u",host_id);
	if(length<0||length>=(int)sizeof(property))return EOVERFLOW;
	if(!fdt_getprop(smsm->tree,smsm->dev->of.node,property,NULL))return 0;
	if((r=of_parse_phandle_with_fixed_args(&smsm->dev->of,property,2,0,&args))!=0)return r;
	if(args.args[1]>=32U)return EINVAL;
	host->ipc_regmap=syscon_node_to_regmap(&args.node);
	if(!host->ipc_regmap)return errno?:EPROBE_DEFER;
	host->ipc_offset=args.args[0];
	host->ipc_bit=args.args[1];
	return 0;
}

int smsm_setup_hosts(qcom_smsm*smsm){
	bool found;
	int r;
	if(unlikely(!smsm||!smsm->hosts||!smsm->tree))return EINVAL;
	smsm->mbox_client=(mbox_client){
		.dev=smsm->dev,
		.name="qcom-smsm",
		.tx_tout_ms=1000U,
	};
	for(unsigned host=0;host<smsm->num_hosts;host++){
		if((r=smsm_parse_mbox(smsm,host,&found))!=0)return r;
		if(found)continue;
		if((r=smsm_parse_ipc(smsm,host))!=0)return r;
	}
	return 0;
}

void smsm_release_hosts(qcom_smsm*smsm){
	if(!smsm||!smsm->hosts)return;
	for(unsigned host=0;host<smsm->num_hosts;host++){
		if(smsm->hosts[host].mbox_chan)mbox_free_channel(smsm->hosts[host].mbox_chan);
		smsm->hosts[host].mbox_chan=NULL;
		smsm->hosts[host].ipc_regmap=NULL;
	}
}

int smsm_acquire_shared_memory(qcom_smsm*smsm){
	size_t states_bytes,mask_cells,mask_bytes,size=0;
	int r;
	if(unlikely(!smsm||smsm->local_host>=smsm->num_entries||smsm->local_host>=smsm->num_hosts))return EINVAL;
	if((size_t)smsm->num_entries>SIZE_MAX/sizeof(uint32_t))return EOVERFLOW;
	states_bytes=(size_t)smsm->num_entries*sizeof(uint32_t);
	if(smsm->num_entries>SIZE_MAX/smsm->num_hosts)return EOVERFLOW;
	mask_cells=(size_t)smsm->num_entries*smsm->num_hosts;
	if(mask_cells>SIZE_MAX/sizeof(uint32_t))return EOVERFLOW;
	mask_bytes=mask_cells*sizeof(uint32_t);
	device_trace_probe(smsm->dev,"smsm-state-alloc");
	r=qcom_smem_alloc(QCOM_SMEM_HOST_ANY,SMSM_SHARED_STATE_ITEM,states_bytes);
	if(r!=0&&r!=EEXIST)return r;
	device_trace_probe(smsm->dev,"smsm-state-get");
	smsm->states=qcom_smem_get(QCOM_SMEM_HOST_ANY,SMSM_SHARED_STATE_ITEM,&size);
	if(!smsm->states)return errno?:ENXIO;
	if(size<states_bytes)return EOVERFLOW;
	smsm->states_size=size;
	device_trace_probe(smsm->dev,"smsm-mask-alloc");
	r=qcom_smem_alloc(QCOM_SMEM_HOST_ANY,SMSM_CPU_INTR_MASK_ITEM,mask_bytes);
	if(r!=0&&r!=EEXIST)return r;
	size=0;
	device_trace_probe(smsm->dev,"smsm-mask-get");
	smsm->intr_mask=qcom_smem_get(QCOM_SMEM_HOST_ANY,SMSM_CPU_INTR_MASK_ITEM,&size);
	if(!smsm->intr_mask)return errno?:ENXIO;
	if(size<mask_bytes)return EOVERFLOW;
	smsm->intr_mask_size=size;
	smsm->local_state=smsm->states+(size_t)smsm->local_host*sizeof(uint32_t);
	smsm->subscription=smsm->intr_mask+(size_t)smsm->local_host*smsm->num_hosts*sizeof(uint32_t);
	return 0;
}

static int smsm_kick_host(smsm_host*host){
	int r;
	if(host->mbox_chan){
		r=mbox_send_message(host->mbox_chan,NULL,0);
		return r<0?-r:0;
	}
	if(host->ipc_regmap)return regmap_write(host->ipc_regmap,host->ipc_offset,(uint32_t)BIT(host->ipc_bit));
	return 0;
}

static int smsm_update_bits(void*private,uint32_t mask,uint32_t value){
	qcom_smsm*smsm=private;
	uint32_t original,new_value,changes;
	uintn_t flags;
	int first=0,r;
	if(unlikely(!smsm||!smsm->local_state||!smsm->subscription))return ENXIO;
	flags=spinlock_lock_irqsave(&smsm->lock);
	if(__atomic_load_n(&smsm->removing,__ATOMIC_ACQUIRE)){
		spinlock_unlock_irqrestore(&smsm->lock,flags);
		return ENXIO;
	}
	original=smsm_read_le32(smsm->local_state);
	new_value=(original&~mask)|(value&mask);
	changes=original^new_value;
	if(changes)smsm_write_le32(smsm->local_state,new_value);
	spinlock_unlock_irqrestore(&smsm->lock,flags);
	if(!changes)return 0;
	mem_barrier();
	for(unsigned host=0;host<smsm->num_hosts;host++){
		uint32_t subscribed=smsm_read_le32(smsm->subscription+(size_t)host*sizeof(uint32_t));
		if((subscribed&changes)&&(r=smsm_kick_host(&smsm->hosts[host]))!=0&&!first)first=r;
	}
	return first;
}

const qcom_smem_state_ops smsm_state_ops={
	.update_bits=smsm_update_bits,
};
