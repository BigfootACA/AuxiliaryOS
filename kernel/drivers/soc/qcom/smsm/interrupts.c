/* SPDX-License-Identifier: GPL-2.0-only */
/* Qualcomm SMSM cascaded interrupt-controller integration. */

#define TAG "qcom-smsm"
#include"qcom-smsm.h"

static bool smsm_parent_irq(unsigned irq,void*argument){
	smsm_entry*entry=argument;
	uint32_t enabled,rising,falling,value,changed,fire;
	uintn_t flags;
	(void)irq;
	if(unlikely(!entry||!entry->smsm||__atomic_load_n(&entry->smsm->removing,__ATOMIC_ACQUIRE)))return false;
	value=smsm_read_le32(entry->remote_state);
	flags=spinlock_lock_irqsave(&entry->lock);
	changed=value^entry->last_value;
	entry->last_value=value;
	enabled=entry->irq_enabled;
	rising=entry->irq_rising;
	falling=entry->irq_falling;
	spinlock_unlock_irqrestore(&entry->lock,flags);
	fire=changed&enabled&((value&rising)|(~value&falling));
	while(fire){
		unsigned bit=(unsigned)__builtin_ctz(fire);
		fire&=fire-1U;
		(void)irq_dispatch_domain(entry->domain,bit,bit);
	}
	return true;
}

static void smsm_irq_enable(irq_data*data){
	smsm_entry*entry=data?data->chip_data:NULL;
	uint32_t mask,value,subscribed;
	uintn_t flags;
	if(!entry||data->hwirq>=SMSM_STATE_BITS)return;
	mask=(uint32_t)BIT(data->hwirq);
	value=smsm_read_le32(entry->remote_state);
	flags=spinlock_lock_irqsave(&entry->lock);
	if(value&mask)entry->last_value|=mask;
	else entry->last_value&=~mask;
	entry->irq_enabled|=mask;
	subscribed=smsm_read_le32(entry->subscription+(size_t)entry->smsm->local_host*sizeof(uint32_t));
	smsm_write_le32(entry->subscription+(size_t)entry->smsm->local_host*sizeof(uint32_t),subscribed|mask);
	spinlock_unlock_irqrestore(&entry->lock,flags);
	mem_barrier();
}

static void smsm_irq_disable(irq_data*data){
	smsm_entry*entry=data?data->chip_data:NULL;
	uint32_t mask,subscribed;
	uintn_t flags;
	if(!entry||data->hwirq>=SMSM_STATE_BITS)return;
	mask=(uint32_t)BIT(data->hwirq);
	flags=spinlock_lock_irqsave(&entry->lock);
	subscribed=smsm_read_le32(entry->subscription+(size_t)entry->smsm->local_host*sizeof(uint32_t));
	smsm_write_le32(entry->subscription+(size_t)entry->smsm->local_host*sizeof(uint32_t),subscribed&~mask);
	entry->irq_enabled&=~mask;
	spinlock_unlock_irqrestore(&entry->lock,flags);
	mem_barrier();
}

static int smsm_irq_set_type(irq_data*data,irq_type type){
	smsm_entry*entry=data?data->chip_data:NULL;
	uint32_t mask;
	uintn_t flags;
	if(unlikely(!entry||data->hwirq>=SMSM_STATE_BITS||(type!=IRQ_TYPE_EDGE_RISING&&type!=IRQ_TYPE_EDGE_FALLING&&type!=IRQ_TYPE_EDGE_BOTH)))return EINVAL;
	mask=(uint32_t)BIT(data->hwirq);
	flags=spinlock_lock_irqsave(&entry->lock);
	if(type&IRQ_TYPE_EDGE_RISING)entry->irq_rising|=mask;
	else entry->irq_rising&=~mask;
	if(type&IRQ_TYPE_EDGE_FALLING)entry->irq_falling|=mask;
	else entry->irq_falling&=~mask;
	spinlock_unlock_irqrestore(&entry->lock,flags);
	return 0;
}

int smsm_irq_get_irqchip_state(
	irq_data*data,irqchip_irq_state which,bool*state
){
	smsm_entry*entry=data?data->chip_data:NULL;
	uint32_t value;
	/* SMSM bits are fixed in the shared state: they always exist. */
	if(which==IRQCHIP_STATE_PUBLISHED)return ENOTSUP;
	if(unlikely(!entry||!state||which!=IRQCHIP_STATE_LINE_LEVEL||data->hwirq>=SMSM_STATE_BITS))
		return EINVAL;
	if(!entry->remote_state)return ENODEV;
	value=smsm_read_le32(entry->remote_state);
	*state=!!(value&(uint32_t)BIT(data->hwirq));
	return 0;
}

static int smsm_irq_translate(irq_domain*domain,const irq_fwspec*spec,uint64_t*hwirq,irq_type*type){
	(void)domain;
	if(unlikely(!spec||!hwirq||!type||spec->param_count!=2||spec->param[0]>=SMSM_STATE_BITS))return EINVAL;
	*hwirq=spec->param[0];
	*type=(irq_type)(spec->param[1]&0xfU);
	return *type==IRQ_TYPE_EDGE_RISING||*type==IRQ_TYPE_EDGE_FALLING||*type==IRQ_TYPE_EDGE_BOTH?0:EINVAL;
}

static int smsm_irq_map(irq_domain*domain,irq_data*data){
	smsm_entry*entry=domain?domain->host_data:NULL;
	if(unlikely(!entry||!data||data->hwirq>=SMSM_STATE_BITS))return EINVAL;
	data->chip=&entry->irqchip;
	data->chip_data=entry;
	return 0;
}

static const irq_domain_ops smsm_irq_domain_ops={
	.translate=smsm_irq_translate,
	.map=smsm_irq_map,
};

static int smsm_register_parent(smsm_entry*entry){
	int r;
	if((r=irq_register(entry->parent_irq,smsm_parent_irq,entry,entry->label))!=0)return r;
	entry->parent_registered=true;
	if(entry->parent_type!=IRQ_TYPE_NONE&&(r=irq_set_type(entry->parent_irq,entry->parent_type))!=0){
		(void)irq_unregister_handler(entry->parent_irq,smsm_parent_irq,entry);
		entry->parent_registered=false;
		return r;
	}
	irq_enable(entry->parent_irq);
	return 0;
}

int smsm_create_inbound(qcom_smsm*smsm,smsm_entry*entry,const of_node*node){
	uint32_t cells;
	int r;
	if(unlikely(!smsm||!entry||!node))return EINVAL;
	if(of_read_u32((of_node*)node,"#interrupt-cells",&cells)!=0||cells!=2U)return EINVAL;
	if((r=of_irq_get((of_node*)node,0,&entry->parent_irq,&entry->parent_type))!=0)return r;
	entry->irqchip=(irq_chip){
		.name=entry->label,
		.data=entry,
		.enable=smsm_irq_enable,
		.disable=smsm_irq_disable,
		.set_type=smsm_irq_set_type,
		.get_state=smsm_irq_get_irqchip_state,
	};
	entry->domain=irq_domain_create(entry->label,smsm->tree,entry->of_node,SMSM_STATE_BITS,&entry->irqchip,&smsm_irq_domain_ops,entry,NULL,0);
	if(!entry->domain)return errno?:ENOMEM;
	if((r=smsm_register_parent(entry))!=0){
		(void)irq_domain_remove(entry->domain);
		entry->domain=NULL;
		return r;
	}
	return 0;
}

int smsm_unregister_parent(smsm_entry*entry){
	int r;
	if(!entry||!entry->parent_registered)return 0;
	irq_disable(entry->parent_irq);
	r=irq_unregister_handler(entry->parent_irq,smsm_parent_irq,entry);
	if(!r)entry->parent_registered=false;
	return r;
}

int smsm_remove_domain(smsm_entry*entry){
	int r;
	if(!entry||!entry->domain)return 0;
	if((r=irq_domain_dispose_mappings(entry->domain))!=0)return r;
	r=irq_domain_remove(entry->domain);
	if(r==0||r==ENOENT)entry->domain=NULL;
	return r==ENOENT?0:r;
}

int smsm_restore_inbound(smsm_entry*entry){
	of_node node;
	if(unlikely(!entry||!entry->configured||!entry->smsm))return EINVAL;
	node=(of_node){
		.fdt=entry->smsm->dev->of.fdt,
		.node=entry->of_node,
	};
	if(!entry->domain)return smsm_create_inbound(entry->smsm,entry,&node);
	if(!entry->parent_registered)return smsm_register_parent(entry);
	return 0;
}

void smsm_clear_subscription(smsm_entry*entry){
	uintn_t flags;
	if(!entry||!entry->subscription||!entry->smsm)return;
	flags=spinlock_lock_irqsave(&entry->lock);
	smsm_write_le32(entry->subscription+(size_t)entry->smsm->local_host*sizeof(uint32_t),0);
	entry->irq_enabled=0;
	spinlock_unlock_irqrestore(&entry->lock,flags);
	mem_barrier();
}
