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
#include<kernel/core/log.h>
#include<kernel/core/kernel.h>
#include<kernel/task/context.h>
#include<kernel/core/irq.h>
#include<kernel/core/spinlock.h>
#include<kernel/soc/cpu.h>
#include<platform.h>
#include<irqflags.h>
#include"irq-private.h"

#define IRQ_ACTION_COUNT 512

struct irq_desc irqs[IRQ_COUNT];
/* The boot CPU takes interrupts before there is an allocator. */
static uint64_t irq_boot_counts[IRQ_COUNT];
uint64_t*irq_cpu_counts[IRQ_STAT_CPU_COUNT]={irq_boot_counts};
static_assert(ARRAYLEN(irq_boot_counts)==ARRAYLEN(irqs),"every interrupt needs a counter");
static struct irq_action irq_actions[IRQ_ACTION_COUNT];
spinlock irq_action_lock=spinlock_initiator;
static spinlock irq_domain_lock=spinlock_initiator;
static irq_domain*domains;
irq_domain*primary_domain;
irq_chip*primary_chip;
unsigned irq_domain_readers;
#if defined(CONFIG_FULL_SELFTEST)
static irq_domain_dispose_test_hook irq_dispose_test_hook;
static void*irq_dispose_test_context;
#endif
uint64_t irqs_total;
uint64_t irqs_spurious;
bool spurious_reported;

void irq_domain_reader_enter(void){
	__atomic_add_fetch(&irq_domain_readers,1,__ATOMIC_SEQ_CST);
}

void irq_domain_reader_exit(void){
	__atomic_sub_fetch(&irq_domain_readers,1,__ATOMIC_SEQ_CST);
}

bool irq_domain_reader_enter_irq(unsigned irq,irq_data**out){
	uintn_t state;
	irq_data*data;
	if(!out||!irq_number_valid(irq))return false;
	state=spinlock_lock_irqsave(&irq_domain_lock);
	data=&irqs[irq].data;
	if(!data->mapped||
		__atomic_load_n(&data->allocating,__ATOMIC_SEQ_CST)){
		spinlock_unlock_irqrestore(&irq_domain_lock,state);
		return false;
	}
	__atomic_add_fetch(&irq_domain_readers,1,__ATOMIC_SEQ_CST);
	spinlock_unlock_irqrestore(&irq_domain_lock,state);
	*out=data;
	return true;
}

#if defined(CONFIG_FULL_SELFTEST)
void irq_domain_set_dispose_test_hook(
	irq_domain_dispose_test_hook hook,void*context
){
	irq_dispose_test_hook=hook;
	irq_dispose_test_context=context;
}
#endif

uintn_t irq_save(void){
	uintn_t flags=arch_local_irq_save();
	cpu*current=cpu_get_current();
	if(current)current->irq_save_depth++;
	cpu_atomic_enter();
	return flags;
}

void irq_restore(uintn_t flags){
	cpu*current=cpu_get_current();
	cpu_atomic_exit();
	if(current&&current->irq_save_depth)current->irq_save_depth--;
	arch_local_irq_restore(flags);
}

bool irq_enabled(void){
	return !arch_irqs_disabled();
}

static unsigned revmap_bucket(uint64_t hwirq){
	return (unsigned)((hwirq^(hwirq>>16)^(hwirq>>32))%IRQ_DOMAIN_BUCKETS);
}

static bool domain_descends_from(irq_domain*domain,irq_domain*parent){
	for (; domain; domain = domain->parent) {
		if (domain == parent)
			return true;
		if (domain->flags & IRQ_DOMAIN_CASCADE)
			return false;
	}
	return false;
}

bool irq_number_valid(unsigned irq){
	return irq<IRQ_COUNT&&irq!=IRQ_SPURIOUS;
}

bool irq_domain_admits(irq_domain *domain)
{
	for (; domain; domain = domain->parent)
		if (!__atomic_load_n(&domain->registered, __ATOMIC_ACQUIRE) ||
		    __atomic_load_n(&domain->closing, __ATOMIC_ACQUIRE))
			return false;
	return true;
}

/*
 * The CPU interface acknowledges an interrupt in the root controller's
 * hardware namespace.  Resolve that root mapping first, then follow the
 * explicit parent_data chain to the leaf.  A child hardware number is local
 * to its domain and may numerically collide with an unrelated root interrupt.
 * The same-number descendant search is retained only for legacy hierarchies
 * which do not publish a root mapping.  Domains are only appended during boot
 * and mappings are published with release semantics, making this lockless in
 * IRQ context.
 */
unsigned irq_find_mapping_hierarchy(irq_domain*root,uint64_t hwirq){
	irq_domain*d;
	irq_data*leaf;
	unsigned irq;
	irq=irq_find_mapping(root,hwirq);
	if(irq==IRQ_SPURIOUS){
		for(d=__atomic_load_n(&domains,__ATOMIC_ACQUIRE);d;d=d->next){
			if(d==root||!domain_descends_from(d,root))continue;
			if((irq=irq_find_mapping(d,hwirq))!=IRQ_SPURIOUS)break;
		}
		if(irq==IRQ_SPURIOUS)return irq;
	}
	leaf=&irqs[irq].data;
	while(leaf->flags&IRQ_DATA_HAS_CHILD){
		irq_data*child=NULL;
		for (unsigned int i = 0; i < IRQ_COUNT; i++) {
			if (!irqs[i].data.mapped || irqs[i].data.allocating ||
			    irqs[i].data.parent_data != leaf)
				continue;
			child = &irqs[i].data;
			break;
		}
		if(!child)break;
		leaf=child;
	}
	return leaf->irq;
}

static irq_domain *irq_domain_create_internal(
	const char *name, void *fdt, int node, uint64_t hwirq_max,
	irq_chip *chip, const irq_domain_ops *ops, void *host_data,
	irq_domain *parent, unsigned int flags, unsigned int parent_irq
)
{
	irq_domain*d;
	uintn_t state;
	int error = 0;
	if(unlikely(!name||!*name||!chip||!hwirq_max))EPRET(EINVAL);
	d=zalloc(sizeof(*d));
	if(unlikely(!d))EPRET(ENOMEM);
	d->name=name;
	d->fdt=fdt;
	d->node=node;
	d->hwirq_max=hwirq_max;
	d->chip=chip;
	d->ops=ops;
	d->host_data=host_data;
	d->parent=parent;
	d->flags=flags;
	d->parent_irq = parent_irq;
	state=spinlock_lock_irqsave(&irq_domain_lock);
	if (flags & IRQ_DOMAIN_CASCADE) {
		irq_data *data = irq_get_data(parent_irq);

		if (!data || data->allocating || (data->flags & IRQ_DATA_HAS_CHILD) ||
		    chip->domain)
			error = EBUSY;
		else
			d->parent = data->domain;
	} else if (!(flags & IRQ_DOMAIN_UNANCHORED)) {
		for (irq_domain *i = domains; i; i = i->next)
			if (!(i->flags & (IRQ_DOMAIN_CASCADE | IRQ_DOMAIN_UNANCHORED)) &&
			    i->fdt == fdt && i->node == node) {
				error = EEXIST;
				break;
			}
	}
	if (!error && d->parent && !d->parent->registered)
		error = ENOENT;
	if (!error && d->parent && !irq_domain_admits(d->parent))
		error = EBUSY;
	if (error) {
		spinlock_unlock_irqrestore(&irq_domain_lock, state);
		free(d);
		EPRET(error);
	}
	d->registered = true;
	d->next=domains;
	__atomic_store_n(&domains,d,__ATOMIC_RELEASE);
	chip->domain=d;
	spinlock_unlock_irqrestore(&irq_domain_lock,state);
	return d;
}

irq_domain *irq_domain_create(
	const char *name, void *fdt, int node, uint64_t hwirq_max,
	irq_chip *chip, const irq_domain_ops *ops, void *host_data,
	irq_domain *parent, unsigned int flags
)
{
	if (flags & IRQ_DOMAIN_CASCADE)
		EPRET(EINVAL);
	return irq_domain_create_internal(name, fdt, node, hwirq_max, chip,
					ops, host_data, parent, flags, IRQ_SPURIOUS);
}

irq_domain *irq_domain_create_cascade(
	const char *name, uint64_t hwirq_max, irq_chip *chip,
	const irq_domain_ops *ops, void *host_data, unsigned int parent_irq
)
{
	if (!irq_number_valid(parent_irq))
		EPRET(EINVAL);
	return irq_domain_create_internal(name, NULL, -1, hwirq_max, chip,
					ops, host_data, NULL, IRQ_DOMAIN_CASCADE, parent_irq);
}

irq_domain*irq_domain_find(void*fdt,int node){
	irq_domain*d;
	uintn_t state=spinlock_lock_irqsave(&irq_domain_lock);
	for (d = domains; d; d = d->next)
		if (!(d->flags & (IRQ_DOMAIN_CASCADE | IRQ_DOMAIN_UNANCHORED)) &&
		    d->fdt == fdt && d->node == node)
			break;
	spinlock_unlock_irqrestore(&irq_domain_lock,state);
	return d;
}

int irq_domain_close(irq_domain *domain)
{
	uintn_t flags, action_flags;

	if (!domain)
		return EINVAL;
	flags = spinlock_lock_irqsave(&irq_domain_lock);
	if (!domain->registered) {
		spinlock_unlock_irqrestore(&irq_domain_lock, flags);
		return ENOENT;
	}
	action_flags = spinlock_lock_irqsave(&irq_action_lock);
	__atomic_store_n(&domain->closing, true, __ATOMIC_RELEASE);
	spinlock_unlock_irqrestore(&irq_action_lock, action_flags);
	spinlock_unlock_irqrestore(&irq_domain_lock, flags);
	return 0;
}

irq_data*irq_get_data(unsigned irq){
	return irq_number_valid(irq)&&irqs[irq].data.mapped?&irqs[irq].data:NULL;
}

unsigned irq_find_mapping(irq_domain*d,uint64_t hwirq){
	irq_data*data;
	if(!d||hwirq>=d->hwirq_max)return IRQ_SPURIOUS;
	for(
		data=__atomic_load_n(&d->revmap[revmap_bucket(hwirq)],__ATOMIC_ACQUIRE);
		data;
		data=__atomic_load_n(&data->revmap_next,__ATOMIC_ACQUIRE)
	)
		if (data->hwirq == hwirq && data->domain == d && data->mapped &&
		    !__atomic_load_n(&data->allocating, __ATOMIC_SEQ_CST))
			return data->irq;
	return IRQ_SPURIOUS;
}

int irq_domain_translate(
	irq_domain*d,const irq_fwspec*spec,uint64_t*hwirq,irq_type*type
){
	if(unlikely(!d||!spec||!hwirq||!type))RET(EINVAL);
	if (d->flags & IRQ_DOMAIN_CASCADE)
		RET(ENOTSUP);
	if(unlikely(spec->fdt!=d->fdt||spec->node!=d->node))RET(ENOENT);
	if(d->ops&&d->ops->translate)return d->ops->translate(d,spec,hwirq,type);
	if(spec->param_count!=1)RET(EINVAL);
	*hwirq=spec->param[0];
	*type=IRQ_TYPE_NONE;
	return *hwirq<d->hwirq_max?0:ERANGE;
}

static int alloc_virq(irq_domain*d,uint64_t hwirq,unsigned*out){
	unsigned start=IRQ_SPI_BASE;
	if((d->flags&IRQ_DOMAIN_IDENTITY)&&hwirq<IRQ_COUNT){
		irq_data*data=&irqs[hwirq].data;
		if((!data->mapped&&!data->allocating)||(data->mapped&&data->domain==d&&data->hwirq==hwirq)){
			*out=(unsigned)hwirq;
			return 0;
		}
	}
	if(d->flags&IRQ_DOMAIN_MSI)start=IRQ_LPI_BASE;
	for(unsigned i=start;i<IRQ_COUNT;i++)
		if(i!=IRQ_SPURIOUS&&!irqs[i].data.mapped&&!irqs[i].data.allocating){
			*out=i;
			return 0;
		}
	RET(ENOSPC);
}

int irq_domain_create_mapping_owned(
	irq_domain*d,uint64_t hwirq,irq_type type,unsigned*out,bool*created
){
	irq_data*data;
	unsigned virq=IRQ_SPURIOUS,bucket,existing;
	uintn_t state;
	int r=0;
	if(unlikely(!d||!out||!created||hwirq>=d->hwirq_max))RET(EINVAL);
	*created=false;
	state=spinlock_lock_irqsave(&irq_domain_lock);
	if (!d->registered) {
		spinlock_unlock_irqrestore(&irq_domain_lock, state);
		RET(ENOENT);
	}
	if (!irq_domain_admits(d)) {
		spinlock_unlock_irqrestore(&irq_domain_lock, state);
		RET(EBUSY);
	}
	if((existing=irq_find_mapping(d,hwirq))!=IRQ_SPURIOUS){
		spinlock_unlock_irqrestore(&irq_domain_lock,state);
		*out=existing;
		return 0;
	}
	for(unsigned i=0;i<IRQ_COUNT;i++)if(irqs[i].data.allocating&&irqs[i].data.domain==d&&irqs[i].data.hwirq==hwirq){
		spinlock_unlock_irqrestore(&irq_domain_lock,state);
		RET(EBUSY);
	}
	if((r=alloc_virq(d,hwirq,&virq))!=0){
		spinlock_unlock_irqrestore(&irq_domain_lock,state);
		return r;
	}
	data=&irqs[virq].data;
	memzero(data,sizeof(*data));
	data->irq=virq;
	data->hwirq=hwirq;
	data->type=type;
	data->chip=d->chip;
	data->domain=d;
	data->chip_data=d->host_data;
	__atomic_store_n(&data->allocating,true,__ATOMIC_SEQ_CST);
	d->map_count++;
	spinlock_unlock_irqrestore(&irq_domain_lock,state);

	/* Mapping a child is allowed to allocate or inspect its parent domain. */
	if (d->ops && d->ops->map) {
		r = d->ops->map(d, data);
		if (r)
			goto unmap;
	}
	state = spinlock_lock_irqsave(&irq_domain_lock);
	if (!irq_domain_admits(d)) {
		spinlock_unlock_irqrestore(&irq_domain_lock, state);
		r = EBUSY;
		goto unmap;
	}
	if ((d->flags & IRQ_DOMAIN_CASCADE) && data->parent_data) {
		spinlock_unlock_irqrestore(&irq_domain_lock, state);
		r = EINVAL;
		goto unmap;
	}
	if (data->parent_data && (!data->parent_data->mapped ||
				 data->parent_data->allocating)) {
		spinlock_unlock_irqrestore(&irq_domain_lock, state);
		r = EBUSY;
		goto unmap;
	}
	if (data->parent_data) {
		for (irq_domain *i = domains; i; i = i->next) {
			if ((i->flags & IRQ_DOMAIN_CASCADE) &&
			    i->parent_irq == data->parent_data->irq) {
				spinlock_unlock_irqrestore(&irq_domain_lock, state);
				r = EBUSY;
				goto unmap;
			}
		}
	}
	if(data->parent_data)data->parent_data->flags|=IRQ_DATA_HAS_CHILD;
	data->mapped=true;
	__atomic_store_n(&data->allocating,false,__ATOMIC_SEQ_CST);
	bucket=revmap_bucket(hwirq);
	data->revmap_next=d->revmap[bucket];
	__atomic_store_n(&d->revmap[bucket],data,__ATOMIC_RELEASE);
	spinlock_unlock_irqrestore(&irq_domain_lock,state);
	*out=virq;
	*created=true;
	irq_route_new(virq);
	return 0;
unmap:
	if (d->ops && d->ops->unmap)
		d->ops->unmap(d, data);
	state = spinlock_lock_irqsave(&irq_domain_lock);
	if (d->map_count)
		d->map_count--;
	memzero(data, sizeof(*data));
	spinlock_unlock_irqrestore(&irq_domain_lock, state);
	return r;
}

int irq_domain_create_mapping(irq_domain*d,uint64_t hwirq,irq_type type,unsigned*out){
	bool created;
	return irq_domain_create_mapping_owned(d,hwirq,type,out,&created);
}

int irq_domain_create_mappings(irq_domain*d,uint64_t first,uint64_t count){
	unsigned*created;
	uint64_t done=0;
	if(unlikely(!d||first>d->hwirq_max||count>d->hwirq_max-first))RET(EINVAL);
	if(!count)return 0;
	if(count>SIZE_MAX/sizeof(*created))RET(EOVERFLOW);
	created=zalloc((size_t)count*sizeof(*created));
	if(unlikely(!created))RET(ENOMEM);
	for(uint64_t i=0;i<count;i++){
		unsigned irq=irq_find_mapping(d,first+i);
		int r;
		if(irq==IRQ_SPURIOUS){
			if((r=irq_domain_create_mapping(d,first+i,IRQ_TYPE_NONE,&irq))!=0){
					while(done)if(created[--done]!=IRQ_SPURIOUS)
						(void)irq_domain_dispose_mapping(created[done]);
					free(created);
					return r;
			}
			created[done++]=irq;
		}
	}
	free(created);
	return 0;
}

int irq_domain_dispose_mapping_checked(
	unsigned int irq, int (*quiesce)(void *context), void *context
)
{
	irq_data*data,*cur,*prev=NULL;
	irq_domain*d;
	unsigned bucket;
	uintn_t state;
	int error;
	if(unlikely(!irq_number_valid(irq)))RET(EINVAL);
	if (quiesce && !irq_enabled())
		RET(EBUSY);
	state=spinlock_lock_irqsave(&irq_domain_lock);
	data=&irqs[irq].data;
	if(!data->mapped){
		spinlock_unlock_irqrestore(&irq_domain_lock,state);
		RET(ENOENT);
	}
	/* Reserve the descriptor before checking actions.  A concurrent probe must
	 * not attach a new handler while the mapping is being torn down. */
	if(data->allocating){
		spinlock_unlock_irqrestore(&irq_domain_lock,state);
		RET(EBUSY);
	}
	for (irq_domain *i = domains; i; i = i->next) {
		if ((i->flags & IRQ_DOMAIN_CASCADE) && i->parent_irq == irq) {
			spinlock_unlock_irqrestore(&irq_domain_lock, state);
			RET(EBUSY);
		}
	}
	for(unsigned i=0;i<IRQ_COUNT;i++){
		bool active=irqs[i].data.mapped||irqs[i].data.allocating;
		if(active&&irqs[i].data.parent_data==data){
			spinlock_unlock_irqrestore(&irq_domain_lock,state);
			RET(EBUSY);
		}
	}
	__atomic_store_n(&data->allocating, true, __ATOMIC_SEQ_CST);
	spinlock_unlock_irqrestore(&irq_domain_lock,state);
	state=spinlock_lock_irqsave(&irq_action_lock);
	if(irqs[irq].actions){
		spinlock_unlock_irqrestore(&irq_action_lock,state);
		state=spinlock_lock_irqsave(&irq_domain_lock);
		__atomic_store_n(&data->allocating,false,__ATOMIC_SEQ_CST);
		spinlock_unlock_irqrestore(&irq_domain_lock,state);
		RET(EBUSY);
	}
	spinlock_unlock_irqrestore(&irq_action_lock,state);
	if (quiesce) {
		irqs[irq].enabled = false;
		while (__atomic_load_n(&irq_domain_readers, __ATOMIC_SEQ_CST))
			cpu_relax();
		error = quiesce(context);
		if (error) {
			state = spinlock_lock_irqsave(&irq_domain_lock);
			__atomic_store_n(&data->allocating, false, __ATOMIC_SEQ_CST);
			spinlock_unlock_irqrestore(&irq_domain_lock, state);
			return error < 0 ? -error : error;
		}
	} else {
		irq_disable(irq);
	}
	state=spinlock_lock_irqsave(&irq_domain_lock);
	/* The descriptor may only be disposed by its original owner. */
	if(!data->mapped){
		spinlock_unlock_irqrestore(&irq_domain_lock,state);
		RET(ENOENT);
	}
	d=data->domain;
	bucket=revmap_bucket(data->hwirq);
	for(cur=d->revmap[bucket];cur;prev=cur,cur=cur->revmap_next)if(cur==data){
		if(prev)prev->revmap_next=cur->revmap_next;
		else d->revmap[bucket]=cur->revmap_next;
		break;
	}
	data->mapped=false;
	__atomic_thread_fence(__ATOMIC_RELEASE);
	if(d->map_count)d->map_count--;
	spinlock_unlock_irqrestore(&irq_domain_lock,state);
	while(__atomic_load_n(&irq_domain_readers,__ATOMIC_SEQ_CST))cpu_relax();
#if defined(CONFIG_FULL_SELFTEST)
	if(irq_dispose_test_hook)
		irq_dispose_test_hook(irq,irq_dispose_test_context);
#endif
	if(d->ops&&d->ops->unmap)d->ops->unmap(d,data);
	state=spinlock_lock_irqsave(&irq_domain_lock);
	if(data->parent_data){
		bool child=false;
		for(unsigned i=0;i<IRQ_COUNT;i++)if(irqs[i].data.mapped&&irqs[i].data.parent_data==data->parent_data){
			child=true;
			break;
		}
		if(!child)data->parent_data->flags&=~IRQ_DATA_HAS_CHILD;
	}
	memzero(data,sizeof(*data));
	spinlock_unlock_irqrestore(&irq_domain_lock,state);
	return 0;
}

int irq_domain_dispose_mapping(unsigned int irq)
{
	return irq_domain_dispose_mapping_checked(irq, NULL, NULL);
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
		spinlock_unlock_irqrestore(&irq_domain_lock,state);
		RET(EBUSY);
	}
	for(cur=domains;cur;cur=cur->next)if(cur->parent==d){
		spinlock_unlock_irqrestore(&irq_domain_lock,state);
		RET(EBUSY);
	}
	for(cur=domains;cur;prev=cur,cur=cur->next)if(cur==d){
		if(prev)prev->next=cur->next;
		else domains=cur->next;
		__atomic_store_n(&d->registered, false, __ATOMIC_RELEASE);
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

int irq_domain_get_affinity(const irq_fwspec*spec,cpumask_t*mask){
	irq_domain*d;
	if(unlikely(!spec||!mask))RET(EINVAL);
	if(unlikely(!(d=irq_domain_find(spec->fdt,spec->node))))RET(EPROBE_DEFER);
	if(!d->ops||!d->ops->get_affinity)return ENOTSUP;
	return d->ops->get_affinity(d,spec,mask);
}

int irq_set_primary_domain(irq_domain*d){
	uintn_t state;
	if(unlikely(!d||!d->chip||d->parent))RET(EINVAL);
	state=spinlock_lock_irqsave(&irq_domain_lock);
	if(primary_domain&&primary_domain!=d){
		spinlock_unlock_irqrestore(&irq_domain_lock,state);
		RET(EBUSY);
	}
	primary_domain=d;
	primary_chip=d->chip;
	d->flags|=IRQ_DOMAIN_PRIMARY;
	spinlock_unlock_irqrestore(&irq_domain_lock,state);
	log_info("interrupt controller: %s",primary_chip->name?:d->name);
	return 0;
}

irq_domain*irq_get_primary_domain(void){
	return primary_domain;
}

void irq_set_chip(irq_chip*c){
	if(unlikely(!c))return;
	if(unlikely(primary_chip&&primary_chip!=c)){
		log_warn("an interrupt controller is already installed");
		return;
	}
	primary_chip=c;
	log_info("interrupt controller: %s",c->name?:"(unnamed)");
}

bool irq_is_ready(void){
	return primary_domain&&primary_chip&&primary_domain->chip==primary_chip;
}

void irq_prepare_cpu(unsigned index){
	static bool warned;
	uint64_t*counts;
	if(index>=ARRAYLEN(irq_cpu_counts)||irq_cpu_counts[index])return;
	if(!(counts=zalloc(IRQ_COUNT*sizeof(*counts)))){
		if(!warned)log_warn("no memory for the interrupt counts of cpu %u",index);
		warned=true;
		return;
	}
	__atomic_store_n(&irq_cpu_counts[index],counts,__ATOMIC_RELEASE);
}

void irq_init_cpu(void){
	if(unlikely(!primary_chip||!primary_chip->init_cpu))return;
	primary_chip->init_cpu(primary_chip);
	for(unsigned i=0;i<IRQ_COUNT;i++)
		if(
			irqs[i].enabled&&irqs[i].data.mapped&&(irqs[i].data.flags&IRQ_DATA_PER_CPU)&&irqs[i].data.chip&&
			irqs[i].data.chip->enable
		)irqs[i].data.chip->enable(&irqs[i].data);
}

void irq_reap_actions_locked(void){
	for(unsigned i=0;i<ARRAYLEN(irq_actions);i++)
		(void)irq_action_reap(&irq_actions[i]);
}

bool irq_action_reap(struct irq_action*a){
	if(!a||!a->retired||!a->reclaimable)return false;
	memzero(a,sizeof(*a));
	return true;
}

int irq_send_ipi(unsigned sgi,uint64_t cpu_mask){
	if(unlikely(sgi>=16||!cpu_mask))RET(EINVAL);
	if(unlikely(!primary_chip))RET(ENODEV);
	if(unlikely(!primary_chip->send_ipi))RET(ENOTSUP);
	return primary_chip->send_ipi(primary_chip,sgi,cpu_mask);
}

static int register_action(unsigned irq,irq_handler fn,void*arg,const char*name,bool exclusive){
	struct irq_action*a,*free_action=NULL;
	uintn_t flags;
	if(unlikely(!irq_number_valid(irq)||!fn))RET(EINVAL);
	if(unlikely(!irq_is_ready()))RET(ENODEV);
	if (unlikely(!irqs[irq].data.mapped || irqs[irq].data.allocating ||
		     !irq_domain_admits(irqs[irq].data.domain)))
		RET(ENXIO);
	flags=spinlock_lock_irqsave(&irq_action_lock);
	irq_reap_actions_locked();
	if (unlikely(!irqs[irq].data.mapped || irqs[irq].data.allocating ||
		     !irq_domain_admits(irqs[irq].data.domain))) {
		spinlock_unlock_irqrestore(&irq_action_lock,flags);
		RET(ENXIO);
	}
	for(a=irqs[irq].actions;a;a=a->next){
		if(exclusive||a->exclusive){
			spinlock_unlock_irqrestore(&irq_action_lock,flags);
			RET(EBUSY);
		}
		if(__atomic_load_n(&a->fn,__ATOMIC_ACQUIRE)==fn&&a->arg==arg){
			spinlock_unlock_irqrestore(&irq_action_lock,flags);
			RET(EEXIST);
		}
	}
	for(unsigned i=0;i<ARRAYLEN(irq_actions);i++)if(!irq_actions[i].allocated){
		free_action=&irq_actions[i];
		break;
	}
	if(unlikely(!free_action)){
		spinlock_unlock_irqrestore(&irq_action_lock,flags);
		RET(ENOSPC);
	}
	free_action->arg=arg;
	free_action->name=name;
	free_action->count=0;
	free_action->next=irqs[irq].actions;
	free_action->allocated=true;
	free_action->retired=false;
	free_action->reclaimable=false;
	free_action->exclusive=exclusive;
	__atomic_store_n(&free_action->fn,fn,__ATOMIC_RELEASE);
	__atomic_store_n(&irqs[irq].actions,free_action,__ATOMIC_RELEASE);
	spinlock_unlock_irqrestore(&irq_action_lock,flags);
	irq_route_new(irq);
	/* IRQ registration may run while a device's TX lock is held.  The
	 * synchronous debug flush can call that same device backend and recurse
	 * into its lock, so defer emission to the normal log flush path. */
	log_printf(LOG_DEBUG,"claimed irq %u for %s",irq,name?:"(unnamed)");
	return 0;
}

int irq_register(unsigned irq,irq_handler fn,void*arg,const char*name){
	return register_action(irq,fn,arg,name,false);
}

int irq_register_exclusive(unsigned irq,irq_handler fn,void*arg,const char*name){
	return register_action(irq,fn,arg,name,true);
}
