/* SPDX-License-Identifier: GPL-2.0-only */
/* SMP2P IRQ, GPIO, SMEM-state, and driver lifecycle integration. */

#define TAG "qcom-smp2p"
#include"qcom-smp2p.h"
#include<kernel/core/of.h>

static int smp2p_state_update(void*private,uint32_t mask,uint32_t value){
	return smp2p_update_entry(private,mask,value);
}

static const qcom_smem_state_ops smp2p_state_ops={
	.update_bits=smp2p_state_update,
};

static int smp2p_gpio_get_direction(gpio_chip*chip,unsigned offset){
	smp2p_entry*entry=gpiochip_get_data(chip);
	if(unlikely(!entry||offset>=32U))return EINVAL;
	return entry->inbound?GPIO_DIRECTION_INPUT:GPIO_DIRECTION_OUTPUT;
}

static int smp2p_gpio_direction_input(gpio_chip*chip,unsigned offset){
	smp2p_entry*entry=gpiochip_get_data(chip);
	if(unlikely(!entry||offset>=32U))return EINVAL;
	return entry->inbound?0:ENOTSUP;
}

static int smp2p_gpio_get(gpio_chip*chip,unsigned offset){
	smp2p_entry*entry=gpiochip_get_data(chip);
	uint32_t value;
	uintn_t flags;
	if(unlikely(!entry||offset>=32U||!entry->value))return EINVAL;
	flags=spinlock_lock_irqsave(&entry->lock);
	value=smp2p_read_le32(entry->value);
	spinlock_unlock_irqrestore(&entry->lock,flags);
	return !!(value&BIT(offset));
}

static int smp2p_gpio_set(gpio_chip*chip,unsigned offset,bool value){
	smp2p_entry*entry=gpiochip_get_data(chip);
	if(unlikely(!entry||offset>=32U))return EINVAL;
	if(entry->inbound)return ENOTSUP;
	return smp2p_update_entry(entry,(uint32_t)BIT(offset),value?(uint32_t)BIT(offset):0);
}

static int smp2p_gpio_direction_output(
	gpio_chip*chip,unsigned offset,bool value
){
	smp2p_entry*entry=gpiochip_get_data(chip);
	if(unlikely(!entry||offset>=32U))return EINVAL;
	if(entry->inbound)return ENOTSUP;
	return smp2p_gpio_set(chip,offset,value);
}

static const gpio_ops smp2p_gpio_ops={
	.get_direction=smp2p_gpio_get_direction,
	.direction_input=smp2p_gpio_direction_input,
	.direction_output=smp2p_gpio_direction_output,
	.get=smp2p_gpio_get,
	.set=smp2p_gpio_set,
};

static bool smp2p_entry_duplicate(
	qcom_smp2p*smp2p,const char name[SMP2P_ENTRY_NAME_SIZE],bool inbound
){
	for(smp2p_entry*entry=smp2p->entries;entry;entry=entry->next)
		if(entry->inbound==inbound&&memcmp(entry->name,name,SMP2P_ENTRY_NAME_SIZE)==0)return true;
	return false;
}

static int smp2p_register_gpio(smp2p_entry*entry,fdt tree){
	if(!fdt_getprop(tree,entry->of_node,"gpio-controller",NULL))return 0;
	entry->gpio=(gpio_chip){
		.label=entry->label,
		.dev=entry->smp2p->dev,
		.of_fdt=tree,
		.of_node=entry->of_node,
		.ops=&smp2p_gpio_ops,
		.driver_data=entry,
		.ngpio=32U,
		.base=-1,
		.of_node_valid=true,
	};
	return gpiochip_add(&entry->gpio);
}

static int smp2p_create_inbound(
	qcom_smp2p*smp2p,smp2p_entry*entry,fdt tree
){
	of_node node={
		.fdt=smp2p->dev->of.fdt,
		.node=entry->of_node,
	};
	uint32_t cells;
	int r;
	if(of_read_u32(&node,"#interrupt-cells",&cells)!=0||cells!=2U)
		return EINVAL;
	entry->irqchip=(irq_chip){
		.name=entry->label,
		.data=entry,
		.enable=smp2p_irq_enable,
		.disable=smp2p_irq_disable,
		.set_type=smp2p_irq_set_type,
		.get_state=smp2p_irq_get_irqchip_state,
	};
	entry->domain=irq_domain_create(entry->label,tree,entry->of_node,32U,&entry->irqchip,&smp2p_irq_domain_ops,entry,NULL,0);
	if(!entry->domain)return errno?:ENOMEM;
	if((r=smp2p_register_gpio(entry,tree))!=0){
		(void)irq_domain_remove(entry->domain);
		entry->domain=NULL;
		return r;
	}
	return 0;
}

static int smp2p_create_outbound(
	qcom_smp2p*smp2p,smp2p_entry*entry,fdt tree
){
	of_node node={
		.fdt=smp2p->dev->of.fdt,
		.node=entry->of_node,
	};
	unsigned total=smp2p_read_le16(smp2p->out+SMP2P_TOTAL_ENTRIES_OFFSET);
	unsigned valid=smp2p_read_le16(smp2p->out+SMP2P_VALID_ENTRIES_OFFSET);
	if(valid>=total||valid>=SMP2P_MAX_ENTRIES)return ENOSPC;
	for(unsigned i=0;i<SMP2P_ENTRY_NAME_SIZE;i++)
		mmio_write8(smp2p->out+SMP2P_ENTRY_OFFSET(valid)+i,(uint8_t)entry->name[i]);
	entry->value=smp2p->out+SMP2P_ENTRY_VALUE_OFFSET(valid);
	smp2p_write_le32(entry->value,0);
	mem_barrier();
	smp2p_write_le16(smp2p->out+SMP2P_VALID_ENTRIES_OFFSET,(uint16_t)(valid+1U));
	if(fdt_getprop(tree,entry->of_node,"#qcom,smem-state-cells",NULL)){
		entry->state=qcom_smem_state_register(&node,&smp2p_state_ops,entry);
		if(!entry->state)return errno?:ENOMEM;
	}
	{
		int r=smp2p_register_gpio(entry,tree);
		if(!r)return 0;
		qcom_smem_state_unregister(entry->state);
		entry->state=NULL;
		return r;
	}
}

static int smp2p_parse_entry(qcom_smp2p*smp2p,fdt tree,int node,bool legacy){
	const char*name;
	smp2p_entry*entry;
	bool inbound;
	int length,r;
	size_t name_length;
	uint32_t remote_pid;
	if(!fdt_is_enabled(tree,node))return 0;
	if(legacy){
		if(fdt_getprop_u32(tree,node,"qcom,remote-pid",0,&remote_pid)<0||remote_pid!=smp2p->remote_pid)return 0;
		inbound=fdt_getprop(tree,node,"qcom,is-inbound",NULL)!=NULL;
	}else inbound=fdt_getprop(tree,node,"interrupt-controller",NULL)!=NULL;
	name=fdt_getprop(tree,node,"qcom,entry-name",&length);
	if(!name||length<=1)return EINVAL;
	name_length=strnlen(name,(size_t)length);
	if(name_length==(size_t)length)return EINVAL;
	if(name_length>=SMP2P_ENTRY_NAME_SIZE){
		if(inbound||legacy)return EINVAL;
		/* Linux terminates outbound DT names within the wire field. */
		name_length=SMP2P_ENTRY_NAME_SIZE-1U;
	}
	if((inbound&&smp2p->inbound_count>=SMP2P_MAX_ENTRIES)||(!inbound&&smp2p->outbound_count>=SMP2P_MAX_ENTRIES))return ENOSPC;
	if(unlikely(!(entry=zalloc(sizeof(*entry)))))return ENOMEM;
	entry->smp2p=smp2p;
	entry->of_node=node;
	entry->inbound=inbound;
	memcpy(entry->name,name,name_length);
	if(smp2p_entry_duplicate(smp2p,entry->name,inbound)){
		free(entry);
		return EEXIST;
	}
	r=snprintf(entry->label,sizeof(entry->label),"%s:%s:%x",smp2p->dev->id,entry->name,(unsigned)node);
	if(r<0||r>=(int)sizeof(entry->label)){
		free(entry);
		return ENAMETOOLONG;
	}
	spinlock_init(&entry->lock);
	if(inbound)r=smp2p_create_inbound(smp2p,entry,tree);
	else r=smp2p_create_outbound(smp2p,entry,tree);
	if(r){
		free(entry);
		return r;
	}
	entry->next=smp2p->entries;
	smp2p->entries=entry;
	if(inbound)smp2p->inbound_count++;
	else smp2p->outbound_count++;
	return 0;
}

int smp2p_parse_entries(qcom_smp2p*smp2p){
	fdt tree=of_node_get_fdt(&smp2p->dev->of);
	int child,r;
	if(unlikely(!tree))return ENODEV;
	if(smp2p->legacy_binding){
		child=-1;
		while((child=of_node_offset_by_compatible(tree,child,"qcom,smp2pgpio"))>=0)
			if((r=smp2p_parse_entry(smp2p,tree,child,true))!=0)return r;
		return 0;
	}
	fdt_for_each_subnode(child,tree,smp2p->dev->of.node){
		if((r=smp2p_parse_entry(smp2p,tree,child,false))!=0)return r;
	}
	return 0;
}

static int smp2p_setup_transport(qcom_smp2p*smp2p){
	of_phandle_args args;
	device*provider;
	fdt tree=of_node_get_fdt(&smp2p->dev->of);
	int length,r;
	if(unlikely(!tree))return ENODEV;
	if(fdt_getprop(tree,smp2p->dev->of.node,"mboxes",&length)){
		if((r=of_parse_phandle_with_args(&smp2p->dev->of,"mboxes","#mbox-cells",0,&args))!=0)return r;
		provider=device_find_by_node(of_node_get_fdt(&args.node),args.node.node);
		if(!provider||provider->status!=DEVICE_STARTED)return EPROBE_DEFER;
		smp2p->mbox_client=(mbox_client){
			.dev=smp2p->dev,
			.name="qcom-smp2p",
			.tx_tout_ms=1000U,
		};
		smp2p->mbox_chan=mbox_request_channel_by_index(smp2p->dev,&smp2p->mbox_client,0);
		return smp2p->mbox_chan?0:EBUSY;
	}
	if(smp2p->legacy_binding){
		if(!smp2p->dev->res||smp2p->dev->res->length<sizeof(uint32_t))return ERANGE;
		if((r=of_read_u32(&smp2p->dev->of,"qcom,irq-bitmask",&smp2p->ipc_mask))!=0)return r;
		if(!smp2p->ipc_mask)return EINVAL;
		smp2p->ipc_base=(uint8_t*)(uintptr_t)smp2p->dev->res->base;
		return 0;
	}
	if((r=of_parse_phandle_with_fixed_args(&smp2p->dev->of,"qcom,ipc",2,0,&args))!=0)return r;
	if(args.args[1]>=32U)return EINVAL;
	smp2p->ipc_regmap=syscon_node_to_regmap(&args.node);
	if(!smp2p->ipc_regmap)return errno?:EPROBE_DEFER;
	smp2p->ipc_offset=args.args[0];
	smp2p->ipc_bit=args.args[1];
	return 0;
}

static int smp2p_register_parent(qcom_smp2p*smp2p){
	int r;
	if((r=irq_register(smp2p->parent_irq,smp2p_parent_irq,smp2p,smp2p->dev->id))!=0)return r;
	smp2p->parent_registered=true;
	if(smp2p->parent_type!=IRQ_TYPE_NONE&&(r=irq_set_type(smp2p->parent_irq,smp2p->parent_type))!=0){
		(void)irq_unregister_handler(smp2p->parent_irq,smp2p_parent_irq,smp2p);
		smp2p->parent_registered=false;
		return r;
	}
	irq_enable(smp2p->parent_irq);
	return 0;
}

static int smp2p_unregister_parent(qcom_smp2p*smp2p){
	int r;
	if(!smp2p->parent_registered)return 0;
	irq_disable(smp2p->parent_irq);
	r=irq_unregister_handler(smp2p->parent_irq,smp2p_parent_irq,smp2p);
	if(!r)smp2p->parent_registered=false;
	return r;
}

static void smp2p_restore_interfaces(qcom_smp2p*smp2p){
	fdt tree=of_node_get_fdt(&smp2p->dev->of);
	for(smp2p_entry*entry=smp2p->entries;entry;entry=entry->next)
		if(entry->inbound&&!entry->domain&&smp2p_create_inbound(smp2p,entry,tree)!=0)
			dev_err(smp2p->dev,"failed to restore SMP2P IRQ domain %s",entry->name);
	for(smp2p_entry*entry=smp2p->entries;entry;entry=entry->next)
		if(!entry->inbound&&!entry->gpio.registered&&gpiochip_add(&entry->gpio)!=0)
			dev_err(smp2p->dev,"failed to restore SMP2P GPIO %s",entry->name);
	if(!smp2p->parent_registered&&smp2p_register_parent(smp2p)!=0)
		dev_err(smp2p->dev,"failed to restore SMP2P parent IRQ");
}

static void smp2p_free_entries(qcom_smp2p*smp2p){
	smp2p_entry*entry=smp2p->entries;
	while(entry){
		smp2p_entry*next=entry->next;
		free(entry);
		entry=next;
	}
	smp2p->entries=NULL;
	smp2p->inbound_count=0;
	smp2p->outbound_count=0;
}

void smp2p_probe_cleanup(qcom_smp2p*smp2p){
	if(!smp2p)return;
	__atomic_store_n(&smp2p->removing,true,__ATOMIC_RELEASE);
	(void)smp2p_unregister_parent(smp2p);
	for(smp2p_entry*entry=smp2p->entries;entry;entry=entry->next)
		if(entry->gpio.registered)(void)gpiochip_remove(&entry->gpio);
	for(smp2p_entry*entry=smp2p->entries;entry;entry=entry->next)
		if(entry->domain){
			(void)irq_domain_dispose_mappings(entry->domain);
			(void)irq_domain_remove(entry->domain);
			entry->domain=NULL;
		}
	for(smp2p_entry*entry=smp2p->entries;entry;entry=entry->next)
		if(entry->state){
			qcom_smem_state_unregister(entry->state);
			entry->state=NULL;
		}
	if(smp2p->out){
		smp2p_write_le16(smp2p->out+SMP2P_VALID_ENTRIES_OFFSET,0);
		(void)smp2p_kick(smp2p);
	}
	if(smp2p->mbox_chan)mbox_free_channel(smp2p->mbox_chan);
	smp2p->mbox_chan=NULL;
	smp2p->ipc_regmap=NULL;
	smp2p->ipc_base=NULL;
	smp2p->ipc_mask=0;
	smp2p_free_entries(smp2p);
}

static int smp2p_legacy_inbound_item(unsigned remote_pid,unsigned*item){
	if(unlikely(!item))return EINVAL;
	switch(remote_pid){
		case 1U:*item=SMP2P_MODEM_SMEM_BASE;return 0;
		case 2U:*item=SMP2P_ADSP_SMEM_BASE;return 0;
		case 3U:*item=SMP2P_SLPI_SMEM_BASE;return 0;
		case 4U:*item=SMP2P_WCNSS_SMEM_BASE;return 0;
		case 5U:*item=SMP2P_CDSP_SMEM_BASE;return 0;
		case 6U:*item=SMP2P_POWER_SMEM_BASE;return 0;
		case 7U:*item=SMP2P_TZ_SMEM_BASE;return 0;
		default:return ENOTSUP;
	}
}

static int smp2p_parse_binding(qcom_smp2p*smp2p){
	int r;
	if((r=of_read_u32(&smp2p->dev->of,"qcom,remote-pid",&smp2p->remote_pid))!=0)return r;
	if(of_count_u32(&smp2p->dev->of,"qcom,smem")==2){
		if((r=of_read_u32_index(&smp2p->dev->of,"qcom,smem",0,&smp2p->smem_items[SMP2P_INBOUND]))!=0)return r;
		if((r=of_read_u32_index(&smp2p->dev->of,"qcom,smem",1,&smp2p->smem_items[SMP2P_OUTBOUND]))!=0)return r;
		return of_read_u32(&smp2p->dev->of,"qcom,local-pid",&smp2p->local_pid);
	}
	smp2p->legacy_binding=true;
	smp2p->local_pid=SMP2P_APPS_PID;
	if((r=smp2p_legacy_inbound_item(smp2p->remote_pid,&smp2p->smem_items[SMP2P_INBOUND]))!=0)return r;
	smp2p->smem_items[SMP2P_OUTBOUND]=SMP2P_APPS_SMEM_BASE+smp2p->remote_pid;
	return 0;
}

static int smp2p_handoff_prepare(device_handoff_participant*participant,void**prepared){
	qcom_smp2p*smp2p=participant->context;
	uint8_t*in=smp2p->in,*out=smp2p->out;
	*prepared=smp2p;
	if(out)dev_debug(
		smp2p->dev,"handoff: outbound v%u features %#x flags %#x, inbound v%u features %#x flags %#x",
		mmio_read8(out+SMP2P_VERSION_OFFSET),smp2p_read_le24(out+SMP2P_FEATURES_OFFSET),
		smp2p_read_le32(out+SMP2P_FLAGS_OFFSET),in?mmio_read8(in+SMP2P_VERSION_OFFSET):0U,
		in?smp2p_read_le24(in+SMP2P_FEATURES_OFFSET):0U,in?smp2p_read_le32(in+SMP2P_FLAGS_OFFSET):0U
	);
	return 0;
}

static int smp2p_handoff_drain(device_handoff_participant*participant,void*prepared){
	(void)participant;
	(void)prepared;
	return 0;
}

static void smp2p_handoff_rollback(device_handoff_participant*participant,void*prepared){
	(void)participant;
	(void)prepared;
}

static void smp2p_handoff_release(device_handoff_participant*participant,void*prepared){
	(void)participant;
	(void)prepared;
}

/*
 * A header both sides once negotiated makes the next OS resume the edge and
 * wait for a restart handshake that a freshly booted remote never answers.
 * The outbound item is left unwritten, as a cold boot leaves it, so the
 * next OS negotiates anew.
 */
static int smp2p_handoff_stop(device_handoff_participant*participant,void*prepared){
	qcom_smp2p*smp2p=prepared;
	(void)participant;
	if(!smp2p||!smp2p->out)return 0;
	mmio_write8(smp2p->out+SMP2P_VERSION_OFFSET,0);
	mem_barrier();
	smp2p_write_le24(smp2p->out+SMP2P_FEATURES_OFFSET,0);
	smp2p_write_le16(smp2p->out+SMP2P_VALID_ENTRIES_OFFSET,0);
	smp2p_write_le32(smp2p->out+SMP2P_FLAGS_OFFSET,0);
	mem_barrier();
	return 0;
}

static const device_handoff_ops smp2p_handoff_ops={
	.prepare=smp2p_handoff_prepare,
	.drain=smp2p_handoff_drain,
	.rollback=smp2p_handoff_rollback,
	.release=smp2p_handoff_release,
	.stop=smp2p_handoff_stop,
};

static int qcom_smp2p_probe(device*dev){
	qcom_smp2p*smp2p;
	int r;
	if(unlikely(!dev||!(smp2p=dev->data)))return EINVAL;
	memzero(smp2p,sizeof(*smp2p));
	smp2p->dev=dev;
	device_trace_probe(dev,"smp2p-binding");
	if((r=smp2p_parse_binding(smp2p))!=0)return r;
	if(smp2p->local_pid>UINT16_MAX||smp2p->remote_pid>UINT16_MAX)
		return ERANGE;
	if(!qcom_smem_is_available())return EPROBE_DEFER;
	device_trace_probe(dev,"smp2p-parent-irq");
	if((r=of_irq_get(&dev->of,0,&smp2p->parent_irq,&smp2p->parent_type))!=0)return r;
	device_trace_probe(dev,"smp2p-transport");
	if((r=smp2p_setup_transport(smp2p))!=0)return r;
	device_trace_probe(dev,"smp2p-outbound");
	if((r=smp2p_allocate_out(smp2p))!=0)goto fail;
	device_trace_probe(dev,"smp2p-entries");
	if((r=smp2p_parse_entries(smp2p))!=0)goto fail;
	device_trace_probe(dev,"smp2p-inbound");
	if((r=smp2p_acquire_in(smp2p))==0){
		if((r=smp2p_validate_in(smp2p))==0)
			(void)smp2p_match_inbound(smp2p,true);
		else if(r==EAGAIN)r=0;
		else goto fail;
	}else if(r==ENOENT||r==ENXIO)r=0;
	else goto fail;
	device_trace_probe(dev,"smp2p-register-irq");
	if((r=smp2p_register_parent(smp2p))!=0)goto fail;
	__atomic_store_n(&smp2p->removing,false,__ATOMIC_RELEASE);
	device_trace_probe(dev,"smp2p-kick");
	if((r=smp2p_kick(smp2p))!=0)goto fail;
	smp2p->handoff=(device_handoff_participant){
		.name=dev->id,
		.ops=&smp2p_handoff_ops,
		.context=smp2p,
		.phase=DEVICE_HANDOFF_PRODUCER,
	};
	device_trace_probe(dev,"smp2p-handoff-register");
	if((r=device_handoff_register(&smp2p->handoff))!=0)goto fail;
	smp2p->handoff_registered=true;
	dev_info(
		dev,"Qualcomm SMP2P %u -> %u, %u inbound, %u outbound",
		smp2p->local_pid,smp2p->remote_pid,smp2p->inbound_count,smp2p->outbound_count
	);
	return 0;
fail:
	device_trace_probe(dev,"smp2p-probe-cleanup");
	smp2p_probe_cleanup(smp2p);
	return r;
}

static int qcom_smp2p_remove(device*dev){
	qcom_smp2p*smp2p=dev?dev->data:NULL;
	int r;
	if(unlikely(!smp2p))return EINVAL;
	if(__atomic_exchange_n(&smp2p->removing,true,__ATOMIC_ACQ_REL))
		return EBUSY;
	if(smp2p->handoff_registered){
		if((r=device_handoff_unregister(&smp2p->handoff))!=0)goto restore;
		smp2p->handoff_registered=false;
	}
	if((r=smp2p_unregister_parent(smp2p))!=0)goto restore_handoff;
	for(smp2p_entry*entry=smp2p->entries;entry;entry=entry->next)
		if(entry->gpio.registered&&(r=gpiochip_remove(&entry->gpio))!=0)
			goto restore_interfaces;
	for(smp2p_entry*entry=smp2p->entries;entry;entry=entry->next)
		if(entry->domain&&(r=irq_domain_dispose_mappings(entry->domain))!=0)
			goto restore_interfaces;
	for(smp2p_entry*entry=smp2p->entries;entry;entry=entry->next)
		if(entry->domain){
			r=irq_domain_remove(entry->domain);
			if(r==ENOENT)entry->domain=NULL;
			else if(r!=0)goto restore_interfaces;
			else entry->domain=NULL;
		}
	for(smp2p_entry*entry=smp2p->entries;entry;entry=entry->next)
		if(entry->state){
			qcom_smem_state_unregister(entry->state);
			entry->state=NULL;
		}
	if(smp2p->out){
		smp2p_write_le16(smp2p->out+SMP2P_VALID_ENTRIES_OFFSET,0);
		(void)smp2p_kick(smp2p);
	}
	if(smp2p->mbox_chan)mbox_free_channel(smp2p->mbox_chan);
	smp2p->mbox_chan=NULL;
	smp2p->ipc_regmap=NULL;
	smp2p->ipc_base=NULL;
	smp2p->ipc_mask=0;
	smp2p_free_entries(smp2p);
	return 0;
restore_interfaces:
	smp2p_restore_interfaces(smp2p);
restore_handoff:
	if(!smp2p->handoff_registered&&device_handoff_register(&smp2p->handoff)==0)smp2p->handoff_registered=true;
restore:
	__atomic_store_n(&smp2p->removing,false,__ATOMIC_RELEASE);
	return r;
}

static const of_match qcom_smp2p_matches[]={
	{"qcom,smp2p",NULL},{NULL,NULL},
};

static driver qcom_smp2p_driver={
	.id="qcom-smp2p",
	.name="Qualcomm Shared Memory Point-to-Point",
	.type=DRIVER_INTC,
	.data_size=sizeof(qcom_smp2p),
	.probe=qcom_smp2p_probe,
	.remove=qcom_smp2p_remove,
	.of=(of_match*)qcom_smp2p_matches,
	.features={.mmio=true,.translatable=true,.irq=true},
};

REGISTER_DRIVER(qcom_smp2p_driver);
