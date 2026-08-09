/*
 * Copyright (C) 2023-2026 BigfootACA <bigfoot@classfun.cn>
 * SPDX-License-Identifier: LGPL-3.0-or-later
 *
 * Interrupt descriptors, chips and firmware translation domains.
 */

#define TAG "irq"
#include<defines.h>
#include<assert.h>
#include<errno.h>
#include<limits.h>
#include<stdint.h>
#include<stddef.h>
#include<stdbool.h>
#include<stdlib.h>
#include<string.h>
#include<kernel/log.h>
#include<kernel/kernel.h>
#include<kernel/context.h>
#include<kernel/irq.h>
#include<kernel/spinlock.h>
#include<platform.h>

#define DAIF_IRQ_BIT BIT(7)
#define IRQ_ACTION_COUNT 512

struct irq_action{
	irq_handler fn;
	void*arg;
	const char*name;
	uint64_t count;
	struct irq_action*next;
	bool allocated;
	bool retired;
};

struct irq_desc{
	irq_data data;
	struct irq_action*actions;
	uint64_t count;
	unsigned readers;
	bool enabled;
};

static struct irq_desc irqs[IRQ_COUNT];
static struct irq_action irq_actions[IRQ_ACTION_COUNT];
static spinlock irq_action_lock=spinlock_initiator;
static spinlock irq_domain_lock=spinlock_initiator;
static irq_domain*domains;
static irq_domain*primary_domain;
static irq_chip*primary_chip;
/* Readers are lockless in hard-IRQ context.  Retired actions are not reused
 * until a grace period has elapsed, so an interrupt can finish walking the
 * old list without observing a recycled callback. */
static unsigned irq_action_readers;
static unsigned irq_domain_readers;
static uint64_t irqs_total;
static uint64_t irqs_spurious;
static bool spurious_reported;

uintn_t irq_save(void){
	uintn_t flags=arm_read_daif();
	arm_disable_irq();
	return flags;
}

void irq_restore(uintn_t flags){arm_write_daif(flags);}
bool irq_enabled(void){return (arm_read_daif()&DAIF_IRQ_BIT)==0;}

static unsigned revmap_bucket(uint64_t hwirq){
	return (unsigned)((hwirq^(hwirq>>16)^(hwirq>>32))%IRQ_DOMAIN_BUCKETS);
}

static bool domain_descends_from(irq_domain*domain,irq_domain*parent){
	for(;domain;domain=domain->parent)if(domain==parent)return true;
	return false;
}

static bool irq_number_valid(unsigned irq){
	return irq<IRQ_COUNT&&irq!=IRQ_SPURIOUS;
}

/*
 * The CPU interface acknowledges an interrupt in the root controller's
 * hardware namespace.  A hierarchical controller such as an ITS owns the
 * leaf descriptor, so prefer child-domain mappings before falling back to
 * the root domain.  Domains are only appended during boot and mappings are
 * published with release semantics, making this lockless in IRQ context.
 */
unsigned irq_find_mapping_hierarchy(irq_domain*root,uint64_t hwirq){
	irq_domain*d;
	irq_data*leaf;
	unsigned irq;
	for(d=__atomic_load_n(&domains,__ATOMIC_ACQUIRE);d;d=d->next){
		if(d==root||!domain_descends_from(d,root))continue;
		if((irq=irq_find_mapping(d,hwirq))!=IRQ_SPURIOUS)return irq;
	}
	irq=irq_find_mapping(root,hwirq);
	if(irq==IRQ_SPURIOUS)return irq;
	leaf=&irqs[irq].data;
	while(leaf->flags&IRQ_DATA_HAS_CHILD){
		irq_data*child=NULL;
		for(unsigned i=0;i<IRQ_COUNT;i++)if(irqs[i].data.mapped&&
			irqs[i].data.parent_data==leaf){child=&irqs[i].data;break;}
		if(!child)break;
		leaf=child;
	}
	return leaf->irq;
}

irq_domain*irq_domain_create(
	const char*name,void*fdt,int node,uint64_t hwirq_max,
	irq_chip*chip,const irq_domain_ops*ops,void*host_data,
	irq_domain*parent,unsigned flags
){
	irq_domain*d;
	uintn_t state;
	if(unlikely(!name||!*name||!chip||!hwirq_max))EPRET(EINVAL);
	if(unlikely(!(d=zalloc(sizeof(*d)))))EPRET(ENOMEM);
	d->name=name,d->fdt=fdt,d->node=node,d->hwirq_max=hwirq_max;
	d->chip=chip,d->ops=ops,d->host_data=host_data,d->parent=parent,d->flags=flags;
	state=spinlock_lock_irqsave(&irq_domain_lock);
	for(irq_domain*i=domains;i;i=i->next)if(i->fdt==fdt&&i->node==node){
		spinlock_unlock_irqrestore(&irq_domain_lock,state);
		free(d);EPRET(EEXIST);
	}
	d->next=domains;
	__atomic_store_n(&domains,d,__ATOMIC_RELEASE);
	chip->domain=d;
	spinlock_unlock_irqrestore(&irq_domain_lock,state);
	return d;
}

irq_domain*irq_domain_find(void*fdt,int node){
	irq_domain*d;
	uintn_t state=spinlock_lock_irqsave(&irq_domain_lock);
	for(d=domains;d;d=d->next)if(d->fdt==fdt&&d->node==node)break;
	spinlock_unlock_irqrestore(&irq_domain_lock,state);
	return d;
}

irq_data*irq_get_data(unsigned irq){
	return irq_number_valid(irq)&&irqs[irq].data.mapped?&irqs[irq].data:NULL;
}

unsigned irq_find_mapping(irq_domain*d,uint64_t hwirq){
	irq_data*data;
	if(!d||hwirq>=d->hwirq_max)return IRQ_SPURIOUS;
	for(data=__atomic_load_n(&d->revmap[revmap_bucket(hwirq)],__ATOMIC_ACQUIRE);
		data;data=__atomic_load_n(&data->revmap_next,__ATOMIC_ACQUIRE))
		if(data->hwirq==hwirq&&data->domain==d&&data->mapped)return data->irq;
	return IRQ_SPURIOUS;
}

int irq_domain_translate(
	irq_domain*d,const irq_fwspec*spec,uint64_t*hwirq,irq_type*type
){
	if(unlikely(!d||!spec||!hwirq||!type))RET(EINVAL);
	if(unlikely(spec->fdt!=d->fdt||spec->node!=d->node))RET(ENOENT);
	if(d->ops&&d->ops->translate)return d->ops->translate(d,spec,hwirq,type);
	if(spec->param_count!=1)RET(EINVAL);
	*hwirq=spec->param[0],*type=IRQ_TYPE_NONE;
	return *hwirq<d->hwirq_max?0:ERANGE;
}

static int alloc_virq(irq_domain*d,uint64_t hwirq,unsigned*out){
	unsigned start=IRQ_SPI_BASE;
	if((d->flags&IRQ_DOMAIN_IDENTITY)&&hwirq<IRQ_COUNT){
		irq_data*data=&irqs[hwirq].data;
		if((!data->mapped&&!data->allocating)||
		   (data->mapped&&data->domain==d&&data->hwirq==hwirq)){
			*out=(unsigned)hwirq;return 0;
		}
	}
	if(d->flags&IRQ_DOMAIN_MSI)start=IRQ_LPI_BASE;
	for(unsigned i=start;i<IRQ_COUNT;i++)
		if(i!=IRQ_SPURIOUS&&!irqs[i].data.mapped&&!irqs[i].data.allocating){
			*out=i;return 0;
		}
	RET(ENOSPC);
}

int irq_domain_create_mapping(
	irq_domain*d,uint64_t hwirq,irq_type type,unsigned*out
){
	irq_data*data;
	unsigned virq,bucket,existing;
	uintn_t state;
	int r=0;
	if(unlikely(!d||!out||hwirq>=d->hwirq_max))RET(EINVAL);
	state=spinlock_lock_irqsave(&irq_domain_lock);
	if((existing=irq_find_mapping(d,hwirq))!=IRQ_SPURIOUS){
		spinlock_unlock_irqrestore(&irq_domain_lock,state);
		*out=existing;return 0;
	}
	for(unsigned i=0;i<IRQ_COUNT;i++)if(irqs[i].data.allocating&&
		irqs[i].data.domain==d&&irqs[i].data.hwirq==hwirq){
		spinlock_unlock_irqrestore(&irq_domain_lock,state);RET(EBUSY);
	}
	if((r=alloc_virq(d,hwirq,&virq))!=0){
		spinlock_unlock_irqrestore(&irq_domain_lock,state);return r;
	}
	data=&irqs[virq].data;
	memzero(data,sizeof(*data));
	data->irq=virq,data->hwirq=hwirq,data->type=type;
	data->chip=d->chip,data->domain=d,data->chip_data=d->host_data;
	data->allocating=true;
	d->map_count++;
	spinlock_unlock_irqrestore(&irq_domain_lock,state);

	/* Mapping a child is allowed to allocate or inspect its parent domain. */
	if(d->ops&&d->ops->map&&(r=d->ops->map(d,data))!=0){
		if(d->ops->unmap)d->ops->unmap(d,data);
		state=spinlock_lock_irqsave(&irq_domain_lock);
		if(d->map_count)d->map_count--;
		memzero(data,sizeof(*data));
		spinlock_unlock_irqrestore(&irq_domain_lock,state);return r;
	}
	state=spinlock_lock_irqsave(&irq_domain_lock);
	if(data->parent_data)data->parent_data->flags|=IRQ_DATA_HAS_CHILD;
	data->mapped=true,data->allocating=false;
	bucket=revmap_bucket(hwirq);
	data->revmap_next=d->revmap[bucket];
	__atomic_store_n(&d->revmap[bucket],data,__ATOMIC_RELEASE);
	spinlock_unlock_irqrestore(&irq_domain_lock,state);
	*out=virq;
	return 0;
}

int irq_domain_create_mappings(irq_domain*d,uint64_t first,uint64_t count){
	unsigned*created;
	uint64_t done=0;
	if(unlikely(!d||first>d->hwirq_max||count>d->hwirq_max-first))RET(EINVAL);
	if(!count)return 0;
	if(count>SIZE_MAX/sizeof(*created))RET(EOVERFLOW);
	if(unlikely(!(created=zalloc((size_t)count*sizeof(*created)))))RET(ENOMEM);
	for(uint64_t i=0;i<count;i++){
		unsigned irq=irq_find_mapping(d,first+i);
		int r;
		if(irq==IRQ_SPURIOUS){
			if((r=irq_domain_create_mapping(d,first+i,IRQ_TYPE_NONE,&irq))!=0){
				while(done)if(created[--done]!=IRQ_SPURIOUS)
					(void)irq_domain_dispose_mapping(created[done]);
				free(created);return r;
			}
			created[done++]=irq;
		}
	}
	free(created);
	return 0;
}

int irq_domain_dispose_mapping(unsigned irq){
	irq_data*data,*cur,*prev=NULL;
	irq_domain*d;
	unsigned bucket;
	uintn_t state;
	if(unlikely(!irq_number_valid(irq)))RET(EINVAL);
	state=spinlock_lock_irqsave(&irq_domain_lock);
	data=&irqs[irq].data;
	if(!data->mapped){spinlock_unlock_irqrestore(&irq_domain_lock,state);RET(ENOENT);}
	/* Reserve the descriptor before checking actions.  A concurrent probe must
	 * not attach a new handler while the mapping is being torn down. */
	if(data->allocating){spinlock_unlock_irqrestore(&irq_domain_lock,state);RET(EBUSY);}
	for(unsigned i=0;i<IRQ_COUNT;i++)if((irqs[i].data.mapped||
		irqs[i].data.allocating)&&irqs[i].data.parent_data==data){
		spinlock_unlock_irqrestore(&irq_domain_lock,state);RET(EBUSY);
	}
	data->allocating=true;
	spinlock_unlock_irqrestore(&irq_domain_lock,state);
	state=spinlock_lock_irqsave(&irq_action_lock);
	if(irqs[irq].actions){
		spinlock_unlock_irqrestore(&irq_action_lock,state);
		state=spinlock_lock_irqsave(&irq_domain_lock);
		data->allocating=false;
		spinlock_unlock_irqrestore(&irq_domain_lock,state);
		RET(EBUSY);
	}
	spinlock_unlock_irqrestore(&irq_action_lock,state);
	irq_disable(irq);
	state=spinlock_lock_irqsave(&irq_domain_lock);
	/* The descriptor may only be disposed by its original owner. */
	if(!data->mapped){
		spinlock_unlock_irqrestore(&irq_domain_lock,state);
		RET(ENOENT);
	}
	d=data->domain,bucket=revmap_bucket(data->hwirq);
	for(cur=d->revmap[bucket];cur;prev=cur,cur=cur->revmap_next)if(cur==data){
		if(prev)prev->revmap_next=cur->revmap_next;else d->revmap[bucket]=cur->revmap_next;
		break;
	}
	data->mapped=false;
	__atomic_thread_fence(__ATOMIC_RELEASE);
	if(d->map_count)d->map_count--;
	spinlock_unlock_irqrestore(&irq_domain_lock,state);
	while(__atomic_load_n(&irq_domain_readers,__ATOMIC_ACQUIRE))cpu_relax();
	if(d->ops&&d->ops->unmap)d->ops->unmap(d,data);
	state=spinlock_lock_irqsave(&irq_domain_lock);
	if(data->parent_data){
		bool child=false;
		for(unsigned i=0;i<IRQ_COUNT;i++)if(irqs[i].data.mapped&&
			irqs[i].data.parent_data==data->parent_data){child=true;break;}
		if(!child)data->parent_data->flags&=~IRQ_DATA_HAS_CHILD;
	}
	memzero(data,sizeof(*data));
	spinlock_unlock_irqrestore(&irq_domain_lock,state);
	return 0;
}

int irq_domain_dispose_mappings(irq_domain*d){
	int first=0;
	if(unlikely(!d))RET(EINVAL);
	for(unsigned i=0;i<IRQ_COUNT;i++){
		irq_data*data=irq_get_data(i);
		int r;
		if(!data||data->domain!=d)continue;
		if((r=irq_domain_dispose_mapping(i))!=0&&!first)first=r;
	}
	return first;
}

int irq_domain_remove(irq_domain*d){
	irq_domain*cur,*prev=NULL;
	uintn_t state;
	if(unlikely(!d))RET(EINVAL);
	state=spinlock_lock_irqsave(&irq_domain_lock);
	if(d->map_count||d==primary_domain){
		spinlock_unlock_irqrestore(&irq_domain_lock,state);RET(EBUSY);
	}
	for(cur=domains;cur;cur=cur->next)if(cur->parent==d){
		spinlock_unlock_irqrestore(&irq_domain_lock,state);RET(EBUSY);
	}
	for(cur=domains;cur;prev=cur,cur=cur->next)if(cur==d){
		if(prev)prev->next=cur->next;else domains=cur->next;
		if(d->chip&&d->chip->domain==d)d->chip->domain=NULL;
		spinlock_unlock_irqrestore(&irq_domain_lock,state);
		/* Readers in hard-IRQ context are lockless; reclaim needs RCU. */
		return 0;
	}
	spinlock_unlock_irqrestore(&irq_domain_lock,state);
	RET(ENOENT);
}

int irq_domain_resolve(const irq_fwspec*spec,unsigned*irq,irq_type*type){
	irq_domain*d;
	uint64_t hwirq;
	irq_type parsed;
	int r;
	if(unlikely(!spec||!irq))RET(EINVAL);
	if(unlikely(!(d=irq_domain_find(spec->fdt,spec->node))))RET(EPROBE_DEFER);
	if((r=irq_domain_translate(d,spec,&hwirq,&parsed))!=0)return r;
	if((r=irq_domain_create_mapping(d,hwirq,parsed,irq))==0&&type)*type=parsed;
	return r;
}

int irq_set_primary_domain(irq_domain*d){
	uintn_t state;
	if(unlikely(!d||!d->chip||d->parent))RET(EINVAL);
	state=spinlock_lock_irqsave(&irq_domain_lock);
	if(primary_domain&&primary_domain!=d){
		spinlock_unlock_irqrestore(&irq_domain_lock,state);RET(EBUSY);
	}
	primary_domain=d,primary_chip=d->chip,d->flags|=IRQ_DOMAIN_PRIMARY;
	spinlock_unlock_irqrestore(&irq_domain_lock,state);
	log_info("interrupt controller: %s",primary_chip->name?:d->name);
	return 0;
}

irq_domain*irq_get_primary_domain(void){return primary_domain;}

void irq_set_chip(irq_chip*c){
	if(unlikely(!c))return;
	if(unlikely(primary_chip&&primary_chip!=c)){
		log_warn("an interrupt controller is already installed");return;
	}
	primary_chip=c;
	log_info("interrupt controller: %s",c->name?:"(unnamed)");
}

bool irq_is_ready(void){return primary_chip!=NULL;}

void irq_init_cpu(void){
	if(unlikely(!primary_chip||!primary_chip->init_cpu))return;
	primary_chip->init_cpu(primary_chip);
	for(unsigned i=0;i<IRQ_COUNT;i++)
		if(irqs[i].enabled&&irqs[i].data.mapped&&
		   (irqs[i].data.flags&IRQ_DATA_PER_CPU)&&irqs[i].data.chip&&
		   irqs[i].data.chip->enable)irqs[i].data.chip->enable(&irqs[i].data);
}

static void irq_reap_actions_locked(void){
	if(__atomic_load_n(&irq_action_readers,__ATOMIC_ACQUIRE))return;
	for(unsigned i=0;i<ARRAYLEN(irq_actions);i++)if(irq_actions[i].retired){
		memzero(&irq_actions[i],sizeof(irq_actions[i]));
	}
}

int irq_send_ipi(unsigned sgi,uint64_t cpu_mask){
	if(unlikely(sgi>=16||!cpu_mask))RET(EINVAL);
	if(unlikely(!primary_chip))RET(ENODEV);
	if(unlikely(!primary_chip->send_ipi))RET(ENOTSUP);
	return primary_chip->send_ipi(primary_chip,sgi,cpu_mask);
}

int irq_register(unsigned irq,irq_handler fn,void*arg,const char*name){
	struct irq_action*a,*free_action=NULL;
	uintn_t flags;
	if(unlikely(!irq_number_valid(irq)||!fn))RET(EINVAL);
	if(unlikely(!irq_is_ready()))RET(ENODEV);
	if(unlikely(!irqs[irq].data.mapped||irqs[irq].data.allocating))RET(ENXIO);
	flags=spinlock_lock_irqsave(&irq_action_lock);
	irq_reap_actions_locked();
	if(unlikely(!irqs[irq].data.mapped||irqs[irq].data.allocating)){
		spinlock_unlock_irqrestore(&irq_action_lock,flags);RET(ENXIO);
	}
	for(a=irqs[irq].actions;a;a=a->next)if(
		__atomic_load_n(&a->fn,__ATOMIC_ACQUIRE)==fn&&a->arg==arg){
		spinlock_unlock_irqrestore(&irq_action_lock,flags);RET(EEXIST);
	}
	for(unsigned i=0;i<ARRAYLEN(irq_actions);i++)if(!irq_actions[i].allocated){
		free_action=&irq_actions[i];break;
	}
	if(unlikely(!free_action)){
		spinlock_unlock_irqrestore(&irq_action_lock,flags);RET(ENOSPC);
	}
	free_action->arg=arg,free_action->name=name,free_action->count=0;
	free_action->next=irqs[irq].actions,free_action->allocated=true;
	__atomic_store_n(&free_action->fn,fn,__ATOMIC_RELEASE);
	__atomic_store_n(&irqs[irq].actions,free_action,__ATOMIC_RELEASE);
	spinlock_unlock_irqrestore(&irq_action_lock,flags);
	/* IRQ registration may run while a device's TX lock is held.  The
	 * synchronous debug flush can call that same device backend and recurse
	 * into its lock, so defer emission to the normal log flush path. */
	log_printf_noflush(LOG_DEBUG,"claimed irq %u for %s",irq,name?:"(unnamed)");
	return 0;
}

static void irq_synchronize(unsigned irq){
	while(__atomic_load_n(&irqs[irq].readers,__ATOMIC_ACQUIRE))cpu_relax();
}

int irq_unregister_handler(unsigned irq,irq_handler fn,void*arg){
	struct irq_action*a,*prev=NULL;
	uintn_t flags;
	bool last=false;
	if(unlikely(!irq_number_valid(irq)||!fn))RET(EINVAL);
	flags=spinlock_lock_irqsave(&irq_action_lock);
	for(a=__atomic_load_n(&irqs[irq].actions,__ATOMIC_ACQUIRE);a;
		prev=a,a=__atomic_load_n(&a->next,__ATOMIC_ACQUIRE)){
		if(__atomic_load_n(&a->fn,__ATOMIC_ACQUIRE)!=fn||a->arg!=arg)continue;
		__atomic_store_n(&a->fn,NULL,__ATOMIC_RELEASE);
		if(prev)__atomic_store_n(&prev->next,a->next,__ATOMIC_RELEASE);
		else __atomic_store_n(&irqs[irq].actions,a->next,__ATOMIC_RELEASE);
		last=__atomic_load_n(&irqs[irq].actions,__ATOMIC_ACQUIRE)==NULL;
		a->retired=true;
		spinlock_unlock_irqrestore(&irq_action_lock,flags);
		if(last)irq_disable(irq);
		irq_synchronize(irq);
		return 0;
	}
	spinlock_unlock_irqrestore(&irq_action_lock,flags);
	return ENOENT;
}

int irq_unregister(unsigned irq){
	struct irq_action*a,*next;
	uintn_t flags;
	if(unlikely(!irq_number_valid(irq)))RET(EINVAL);
	irq_disable(irq);
	flags=spinlock_lock_irqsave(&irq_action_lock);
	a=__atomic_exchange_n(&irqs[irq].actions,NULL,__ATOMIC_ACQ_REL);
	while(a){
		next=__atomic_load_n(&a->next,__ATOMIC_ACQUIRE);
		__atomic_store_n(&a->fn,NULL,__ATOMIC_RELEASE);
		a->retired=true;
		a=next;
	}
	irq_reap_actions_locked();
	spinlock_unlock_irqrestore(&irq_action_lock,flags);
	irq_synchronize(irq);
	return 0;
}

void irq_enable(unsigned irq){
	irq_data*data;
	if(unlikely(!irq_number_valid(irq)||!irq_is_ready()||
		!(data=irq_get_data(irq))||data->allocating))return;
	irqs[irq].enabled=true;
	if(data->chip&&data->chip->enable)data->chip->enable(data);
}

void irq_disable(unsigned irq){
	irq_data*data;
	if(unlikely(!irq_number_valid(irq)))return;
	irqs[irq].enabled=false;
	if((data=irq_get_data(irq))&&data->chip&&data->chip->disable)data->chip->disable(data);
}

int irq_set_type(unsigned irq,irq_type type){
	irq_data*data;
	if(unlikely(!irq_number_valid(irq)))RET(EINVAL);
	if(unlikely(type!=IRQ_TYPE_EDGE_RISING&&type!=IRQ_TYPE_EDGE_FALLING&&
		type!=IRQ_TYPE_EDGE_BOTH&&type!=IRQ_TYPE_LEVEL_HIGH&&type!=IRQ_TYPE_LEVEL_LOW))RET(EINVAL);
	if(unlikely(!(data=irq_get_data(irq))||data->allocating))RET(ENXIO);
	if(unlikely(!data->chip||!data->chip->set_type))RET(ENOTSUP);
	int r=data->chip->set_type(data,type);
	if(!r)data->type=type;
	return r;
}

int irq_set_affinity(unsigned irq,uint64_t cpu_mask){
	irq_data*data;
	if(unlikely(!irq_number_valid(irq)||!cpu_mask))RET(EINVAL);
	if(unlikely(!(data=irq_get_data(irq))||data->allocating))RET(ENXIO);
	if(data->flags&IRQ_DATA_PER_CPU)RET(ENOTSUP);
	if(unlikely(!data->chip||!data->chip->set_affinity))RET(ENOTSUP);
	return data->chip->set_affinity(data,cpu_mask);
}

uint64_t irq_count(void){return irqs_total;}

bool irq_dispatch_domain(irq_domain*root,uint64_t hwirq,uint64_t token){
	unsigned irq;
	struct irq_desc*d;
	struct irq_action*a;
	irq_handler fn;
	bool handled=false;
	if(unlikely(!root||hwirq==UINT64_MAX))return false;
	__atomic_add_fetch(&irq_domain_readers,1,__ATOMIC_ACQUIRE);
	irq=irq_find_mapping_hierarchy(root,hwirq);
	if(unlikely(!irq_number_valid(irq))){
		irq_data raw={.hwirq=hwirq,.chip=root->chip,.domain=root,
			.chip_data=root->host_data};
		irqs_spurious++;
		if(root->chip&&root->chip->disable)root->chip->disable(&raw);
		if(root->chip&&root->chip->eoi)root->chip->eoi(&raw,token);
		__atomic_sub_fetch(&irq_domain_readers,1,__ATOMIC_RELEASE);
		return false;
	}
	irqs_total++,d=&irqs[irq],d->count++;
	__atomic_add_fetch(&d->readers,1,__ATOMIC_ACQUIRE);
	__atomic_add_fetch(&irq_action_readers,1,__ATOMIC_ACQUIRE);
	if(likely(d->enabled))for(a=__atomic_load_n(&d->actions,__ATOMIC_ACQUIRE);a;
		a=__atomic_load_n(&a->next,__ATOMIC_ACQUIRE)){
		fn=__atomic_load_n(&a->fn,__ATOMIC_ACQUIRE);
		if(fn&&fn(irq,a->arg)){a->count++;handled=true;}
	}
	if(unlikely(!handled)){
		irqs_spurious++;
		if(!spurious_reported){
			spurious_reported=true;
			log_warn("unclaimed irq %u (hwirq %"FMT_U64"), masking it",irq,hwirq);
		}
		d->enabled=false;
		if(d->data.chip&&d->data.chip->disable)d->data.chip->disable(&d->data);
	}
	if(likely(d->data.chip&&d->data.chip->eoi))d->data.chip->eoi(&d->data,token);
	__atomic_sub_fetch(&irq_action_readers,1,__ATOMIC_RELEASE);
	__atomic_sub_fetch(&d->readers,1,__ATOMIC_RELEASE);
	__atomic_sub_fetch(&irq_domain_readers,1,__ATOMIC_RELEASE);
	return handled;
}

void irq_handle(cpu_context*ctx){
	uint64_t token,hwirq;
	(void)ctx;
	if(unlikely(__atomic_load_n(&panic_stop,__ATOMIC_ACQUIRE)))cpu_freeze();
	if(unlikely(!primary_chip||!primary_chip->ack)){
		arm_disable_irq();return;
	}
	token=primary_chip->ack(primary_chip);
	hwirq=primary_chip->irq_to_hwirq?
		primary_chip->irq_to_hwirq(primary_chip,token):token;
	if(unlikely(hwirq==UINT64_MAX))return;
	(void)irq_dispatch_domain(primary_domain,hwirq,token);
}

void irq_dump(void){
	log_verb("%"FMT_U64" interrupts serviced, %"FMT_U64" spurious",irqs_total,irqs_spurious);
	for(unsigned i=0;i<IRQ_COUNT;i++){
		struct irq_action*a;
		if(!(a=__atomic_load_n(&irqs[i].actions,__ATOMIC_ACQUIRE)))continue;
		for(;a;a=__atomic_load_n(&a->next,__ATOMIC_ACQUIRE))log_verb(
			"  irq %u/hw %"FMT_U64" %s: %"FMT_U64" handled / %"FMT_U64" total (%s)",
			i,irqs[i].data.hwirq,a->name?:"(unnamed)",a->count,irqs[i].count,
			irqs[i].enabled?"enabled":"disabled"
		);
	}
}
