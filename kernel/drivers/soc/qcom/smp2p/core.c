/* SPDX-License-Identifier: GPL-2.0-only */
/* Qualcomm Shared Memory Point-to-Point, adapted from Linux smp2p.c. */

#define TAG "qcom-smp2p"
#include"qcom-smp2p.h"

uint16_t smp2p_read_le16(const void*pointer){
	const uint8_t*p=pointer;
	return (uint16_t)mmio_read8((void*)(p+0))|
		((uint16_t)mmio_read8((void*)(p+1))<<8);
}

uint32_t smp2p_read_le24(const void*pointer){
	const uint8_t*p=pointer;
	return (uint32_t)mmio_read8((void*)(p+0))|
		((uint32_t)mmio_read8((void*)(p+1))<<8)|
		((uint32_t)mmio_read8((void*)(p+2))<<16);
}

uint32_t smp2p_read_le32(const void*pointer){
	const uint8_t*p=pointer;
	return (uint32_t)mmio_read8((void*)(p+0))|
		((uint32_t)mmio_read8((void*)(p+1))<<8)|
		((uint32_t)mmio_read8((void*)(p+2))<<16)|
		((uint32_t)mmio_read8((void*)(p+3))<<24);
}

void smp2p_write_le16(void*pointer,uint16_t value){
	uint8_t*p=pointer;
	mmio_write8(p+0,(uint8_t)value);
	mmio_write8(p+1,(uint8_t)(value>>8));
}

void smp2p_write_le24(void*pointer,uint32_t value){
	uint8_t*p=pointer;
	mmio_write8(p+0,(uint8_t)value);
	mmio_write8(p+1,(uint8_t)(value>>8));
	mmio_write8(p+2,(uint8_t)(value>>16));
}

void smp2p_write_le32(void*pointer,uint32_t value){
	uint8_t*p=pointer;
	mmio_write8(p+0,(uint8_t)value);
	mmio_write8(p+1,(uint8_t)(value>>8));
	mmio_write8(p+2,(uint8_t)(value>>16));
	mmio_write8(p+3,(uint8_t)(value>>24));
}

static void smp2p_zero(void*pointer,size_t length){
	uint8_t*p=pointer;
	for(size_t i=0;i<length;i++)mmio_write8(p+i,0);
}

int smp2p_kick(qcom_smp2p*smp2p){
	int r;
	if(unlikely(!smp2p))return EINVAL;
	mem_barrier();
	if(smp2p->mbox_chan){
		r=mbox_send_message(smp2p->mbox_chan,NULL,0);
		return r<0?-r:0;
	}
	if(smp2p->ipc_base){
		mmio_write32(smp2p->ipc_base,smp2p->ipc_mask);
		return 0;
	}
	if(!smp2p->ipc_regmap)return ENODEV;
	return regmap_write(smp2p->ipc_regmap,smp2p->ipc_offset,(uint32_t)BIT(smp2p->ipc_bit));
}

static bool smp2p_remote_name_equal(
	const uint8_t*remote,const char local[SMP2P_ENTRY_NAME_SIZE]
){
	for(unsigned i=0;i<SMP2P_ENTRY_NAME_SIZE;i++)
		if(mmio_read8((void*)(remote+i))!=(uint8_t)local[i])return false;
	return true;
}

static bool smp2p_remote_names_equal(
	const uint8_t*first,const uint8_t*second
){
	for(unsigned i=0;i<SMP2P_ENTRY_NAME_SIZE;i++)
		if(mmio_read8((void*)(first+i))!=mmio_read8((void*)(second+i)))
			return false;
	return true;
}

int smp2p_validate_in(qcom_smp2p*smp2p){
	uint8_t version;
	uint16_t total,valid;
	if(!smp2p->in||smp2p->in_size<SMP2P_HEADER_SIZE)return EOVERFLOW;
	version=mmio_read8(smp2p->in+SMP2P_VERSION_OFFSET);
	if(!version)return EAGAIN;
	mem_barrier();
	if(version>SMP2P_MAX_VERSION)return ENOTSUP;
	if(smp2p_read_le32(smp2p->in+SMP2P_MAGIC_OFFSET)!=SMP2P_MAGIC)
		return EINVAL;
	if(smp2p_read_le16(smp2p->in+SMP2P_LOCAL_PID_OFFSET)!=smp2p->remote_pid)return EINVAL;
	if(smp2p_read_le16(smp2p->in+SMP2P_REMOTE_PID_OFFSET)!=smp2p->local_pid)return EINVAL;
	total=smp2p_read_le16(smp2p->in+SMP2P_TOTAL_ENTRIES_OFFSET);
	valid=smp2p_read_le16(smp2p->in+SMP2P_VALID_ENTRIES_OFFSET);
	if(!total||total>SMP2P_MAX_ENTRIES||valid>total||SMP2P_HEADER_SIZE+(size_t)total*SMP2P_ENTRY_SIZE>smp2p->in_size)
		return EOVERFLOW;
	for(unsigned i=0;i<valid;i++)for(unsigned j=0;j<i;j++)
		if(smp2p_remote_names_equal(smp2p->in+SMP2P_ENTRY_OFFSET(i),smp2p->in+SMP2P_ENTRY_OFFSET(j)))return EEXIST;
	return 0;
}

int smp2p_acquire_in(qcom_smp2p*smp2p){
	size_t size=0;
	uint8_t*item;
	item=qcom_smem_get(smp2p->remote_pid,smp2p->smem_items[SMP2P_INBOUND],&size);
	if(!item)return errno?:ENXIO;
	smp2p->in=item;
	smp2p->in_size=size;
	return 0;
}

static int smp2p_in_version(qcom_smp2p*smp2p,unsigned*version){
	size_t size=0;
	uint8_t*item;
	if(unlikely(!version))return EINVAL;
	*version=0;
	item=qcom_smem_get(smp2p->remote_pid,smp2p->smem_items[SMP2P_INBOUND],&size);
	if(!item){
		int r=errno?:ENXIO;
		return r==ENOENT||r==ENXIO?0:r;
	}
	if(size<=SMP2P_VERSION_OFFSET)return EOVERFLOW;
	*version=mmio_read8(item+SMP2P_VERSION_OFFSET);
	return *version<=SMP2P_MAX_VERSION?0:ENOTSUP;
}

int smp2p_allocate_out(qcom_smp2p*smp2p){
	unsigned in_version=0;
	size_t size=0;
	uint8_t*out;
	int r;
	device_trace_probe(smp2p->dev,"smp2p-out-version");
	if((r=smp2p_in_version(smp2p,&in_version))!=0)return r;
	device_trace_probe(smp2p->dev,"smp2p-out-alloc");
	r=qcom_smem_alloc(smp2p->remote_pid,smp2p->smem_items[SMP2P_OUTBOUND],SMP2P_ITEM_SIZE);
	if(r&&r!=EEXIST)return r;
	device_trace_probe(smp2p->dev,"smp2p-out-get");
	out=qcom_smem_get(smp2p->remote_pid,smp2p->smem_items[SMP2P_OUTBOUND],&size);
	if(!out)return errno?:ENXIO;
	if(size<SMP2P_ITEM_SIZE)return EOVERFLOW;
	smp2p->out=out;
	smp2p->out_size=size;
	device_trace_probe(smp2p->dev,"smp2p-out-initialize");
	smp2p_zero(out,SMP2P_ITEM_SIZE);
	smp2p_write_le32(out+SMP2P_MAGIC_OFFSET,SMP2P_MAGIC);
	smp2p_write_le16(out+SMP2P_LOCAL_PID_OFFSET,(uint16_t)smp2p->local_pid);
	smp2p_write_le16(out+SMP2P_REMOTE_PID_OFFSET,(uint16_t)smp2p->remote_pid);
	smp2p_write_le16(out+SMP2P_TOTAL_ENTRIES_OFFSET,SMP2P_MAX_ENTRIES);
	smp2p_write_le16(out+SMP2P_VALID_ENTRIES_OFFSET,0);
	smp2p_write_le24(out+SMP2P_FEATURES_OFFSET,SMP2P_ALL_FEATURES);
	mem_barrier();
	mmio_write8(out+SMP2P_VERSION_OFFSET,(uint8_t)(in_version?:SMP2P_MAX_VERSION));
	device_trace_probe(smp2p->dev,"smp2p-out-kick");
	return smp2p_kick(smp2p);
}

int smp2p_match_inbound(qcom_smp2p*smp2p,bool initialize){
	unsigned valid=smp2p_read_le16(smp2p->in+SMP2P_VALID_ENTRIES_OFFSET);
	if(valid<smp2p->scanned_entries){
		for(smp2p_entry*entry=smp2p->entries;entry;entry=entry->next)
			if(entry->inbound){
				entry->value=NULL;
				entry->last_value=0;
			}
		smp2p->scanned_entries=0;
	}
	for(unsigned i=smp2p->scanned_entries;i<valid;i++){
		uint8_t*name=smp2p->in+SMP2P_ENTRY_OFFSET(i);
		for(smp2p_entry*entry=smp2p->entries;entry;entry=entry->next){
			if(!entry->inbound||!smp2p_remote_name_equal(name,entry->name))
				continue;
			entry->value=smp2p->in+SMP2P_ENTRY_VALUE_OFFSET(i);
			if(initialize)entry->last_value=smp2p_read_le32(entry->value);
			break;
		}
	}
	smp2p->scanned_entries=valid;
	return 0;
}

static void smp2p_negotiate(qcom_smp2p*smp2p){
	uint8_t in_version=mmio_read8(smp2p->in+SMP2P_VERSION_OFFSET);
	uint8_t out_version=mmio_read8(smp2p->out+SMP2P_VERSION_OFFSET);
	uint32_t features;
	if(in_version==out_version){
		features=smp2p_read_le24(smp2p->out+SMP2P_FEATURES_OFFSET)&
			smp2p_read_le24(smp2p->in+SMP2P_FEATURES_OFFSET);
		smp2p_write_le24(smp2p->out+SMP2P_FEATURES_OFFSET,features);
		smp2p->ssr_ack_enabled=!!(features&SMP2P_FEATURE_SSR_ACK);
		smp2p->negotiation_done=true;
	}else if(in_version&&in_version<out_version){
		mmio_write8(smp2p->out+SMP2P_VERSION_OFFSET,in_version);
		(void)smp2p_kick(smp2p);
	}else smp2p->negotiation_done=false;
}

static bool smp2p_check_ssr(qcom_smp2p*smp2p,bool*restart_done){
	bool restart;
	if(!smp2p->ssr_ack_enabled)return false;
	*restart_done=!!(smp2p_read_le32(smp2p->in+SMP2P_FLAGS_OFFSET)&
		BIT(SMP2P_RESTART_DONE_BIT));
	restart=*restart_done!=smp2p->ssr_ack;
	if(restart)for(smp2p_entry*entry=smp2p->entries;entry;entry=entry->next)
		if(entry->inbound&&entry->value)entry->last_value=0;
	return restart;
}

static void smp2p_ack_ssr(qcom_smp2p*smp2p,bool restart_done){
	uint32_t flags=smp2p_read_le32(smp2p->out+SMP2P_FLAGS_OFFSET);
	smp2p->ssr_ack=restart_done;
	flags&=~(uint32_t)BIT(SMP2P_RESTART_ACK_BIT);
	if(restart_done)flags|=(uint32_t)BIT(SMP2P_RESTART_ACK_BIT);
	smp2p_write_le32(smp2p->out+SMP2P_FLAGS_OFFSET,flags);
	(void)smp2p_kick(smp2p);
}

static void smp2p_notify_inbound(qcom_smp2p*smp2p){
	(void)smp2p_match_inbound(smp2p,false);
	for(smp2p_entry*entry=smp2p->entries;entry;entry=entry->next){
		uint32_t enabled,rising,falling,value,status,fire;
		uintn_t flags;
		if(!entry->inbound||!entry->value)continue;
		value=smp2p_read_le32(entry->value);
		status=value^entry->last_value;
		entry->last_value=value;
		if(!status)continue;
		flags=spinlock_lock_irqsave(&entry->lock);
		enabled=entry->irq_enabled;
		rising=entry->irq_rising;
		falling=entry->irq_falling;
		spinlock_unlock_irqrestore(&entry->lock,flags);
		fire=status&enabled&((value&rising)|(~value&falling));
		while(fire){
			unsigned bit=(unsigned)__builtin_ctz(fire);
			fire&=fire-1U;
			(void)irq_dispatch_domain(entry->domain,bit,bit);
		}
	}
}

bool smp2p_parent_irq(unsigned irq,void*argument){
	qcom_smp2p*smp2p=argument;
	bool restart=false,restart_done=false;
	int r;
	(void)irq;
	if(unlikely(!smp2p||__atomic_load_n(&smp2p->removing,__ATOMIC_ACQUIRE)))
		return false;
	if(!smp2p->in&&(r=smp2p_acquire_in(smp2p))!=0)return true;
	if((r=smp2p_validate_in(smp2p))!=0){
		if(r!=EAGAIN&&!smp2p->protocol_error_logged){
			dev_err(smp2p->dev,"invalid inbound SMP2P item: %s",strerror(r));
			smp2p->protocol_error_logged=true;
		}
		return true;
	}
	smp2p->protocol_error_logged=false;
	if(!smp2p->negotiation_done||mmio_read8(smp2p->in+SMP2P_VERSION_OFFSET)!=mmio_read8(smp2p->out+SMP2P_VERSION_OFFSET))smp2p_negotiate(smp2p);
	if(smp2p->negotiation_done){
		restart=smp2p_check_ssr(smp2p,&restart_done);
		smp2p_notify_inbound(smp2p);
		if(restart)smp2p_ack_ssr(smp2p,restart_done);
	}
	return true;
}

void smp2p_irq_enable(irq_data*data){
	smp2p_entry*entry=data?data->chip_data:NULL;
	uintn_t flags;
	if(!entry||data->hwirq>=32U)return;
	flags=spinlock_lock_irqsave(&entry->lock);
	entry->irq_enabled|=(uint32_t)BIT(data->hwirq);
	spinlock_unlock_irqrestore(&entry->lock,flags);
}

void smp2p_irq_disable(irq_data*data){
	smp2p_entry*entry=data?data->chip_data:NULL;
	uintn_t flags;
	if(!entry||data->hwirq>=32U)return;
	flags=spinlock_lock_irqsave(&entry->lock);
	entry->irq_enabled&=~(uint32_t)BIT(data->hwirq);
	spinlock_unlock_irqrestore(&entry->lock,flags);
}

int smp2p_irq_set_type(irq_data*data,irq_type type){
	smp2p_entry*entry=data?data->chip_data:NULL;
	uint32_t mask;
	uintn_t flags;
	if(unlikely(!entry||data->hwirq>=32U||(type!=IRQ_TYPE_EDGE_RISING&&type!=IRQ_TYPE_EDGE_FALLING&&type!=IRQ_TYPE_EDGE_BOTH)))return EINVAL;
	mask=(uint32_t)BIT(data->hwirq);
	flags=spinlock_lock_irqsave(&entry->lock);
	if(type&IRQ_TYPE_EDGE_RISING)entry->irq_rising|=mask;
	else entry->irq_rising&=~mask;
	if(type&IRQ_TYPE_EDGE_FALLING)entry->irq_falling|=mask;
	else entry->irq_falling&=~mask;
	spinlock_unlock_irqrestore(&entry->lock,flags);
	return 0;
}

int smp2p_irq_get_irqchip_state(
	irq_data*data,irqchip_irq_state which,bool*state
){
	smp2p_entry*entry=data?data->chip_data:NULL;
	uint32_t value;
	uintn_t flags;
	if(unlikely(!entry||!state||data->hwirq>=32U))return EINVAL;
	/* The remote publishes its entry when it starts: until then it has raised nothing. */
	if(which==IRQCHIP_STATE_PUBLISHED){
		*state=__atomic_load_n(&entry->value,__ATOMIC_ACQUIRE)!=NULL;
		return 0;
	}
	if(unlikely(which!=IRQCHIP_STATE_LINE_LEVEL))return EINVAL;
	if(!entry->value)return ENODEV;
	flags=spinlock_lock_irqsave(&entry->lock);
	value=smp2p_read_le32(entry->value);
	spinlock_unlock_irqrestore(&entry->lock,flags);
	*state=!!(value&(uint32_t)BIT(data->hwirq));
	return 0;
}

static int smp2p_irq_translate(
	irq_domain*domain,const irq_fwspec*spec,uint64_t*hwirq,irq_type*type
){
	(void)domain;
	if(unlikely(!spec||!hwirq||!type||spec->param_count!=2||spec->param[0]>=32U))return EINVAL;
	*hwirq=spec->param[0];
	*type=(irq_type)(spec->param[1]&0xfU);
	/* NONE leaves the edge to the consumer, as downstream bindings write it. */
	return *type==IRQ_TYPE_NONE||*type==IRQ_TYPE_EDGE_RISING||*type==IRQ_TYPE_EDGE_FALLING||
		*type==IRQ_TYPE_EDGE_BOTH?0:EINVAL;
}

static int smp2p_irq_map(irq_domain*domain,irq_data*data){
	smp2p_entry*entry=domain?domain->host_data:NULL;
	if(unlikely(!entry||!data||data->hwirq>=32U))return EINVAL;
	data->chip=&entry->irqchip;
	data->chip_data=entry;
	return 0;
}

const irq_domain_ops smp2p_irq_domain_ops={
	.translate=smp2p_irq_translate,
	.map=smp2p_irq_map,
};

int smp2p_update_entry(
	smp2p_entry*entry,uint32_t mask,uint32_t value
){
	uint32_t old,new_value;
	uintn_t flags;
	if(unlikely(!entry||!entry->value))return ENXIO;
	flags=spinlock_lock_irqsave(&entry->lock);
	if(__atomic_load_n(&entry->smp2p->removing,__ATOMIC_ACQUIRE)){
		spinlock_unlock_irqrestore(&entry->lock,flags);
		return ENXIO;
	}
	old=smp2p_read_le32(entry->value);
	new_value=(old&~mask)|(value&mask);
	if(new_value!=old)smp2p_write_le32(entry->value,new_value);
	spinlock_unlock_irqrestore(&entry->lock,flags);
	if(new_value==old)return 0;
	return smp2p_kick(entry->smp2p);
}
