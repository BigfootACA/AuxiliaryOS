/*
 * Copyright (C) 2023-2026 BigfootACA <bigfoot@classfun.cn>
 * SPDX-License-Identifier: LGPL-3.0-or-later
 *
 * Interrupt action teardown, dispatch, and diagnostics.
 */

#define TAG "irq"
#include<defines.h>
#include<assert.h>
#include<errno.h>
#include<limits.h>
#include<stdint.h>
#include<stddef.h>
#include<stdbool.h>
#include<kernel/core/log.h>
#include<kernel/core/kernel.h>
#include<kernel/core/panic.h>
#include<kernel/task/context.h>
#include<kernel/core/irq.h>
#include<kernel/core/spinlock.h>
#include<kernel/soc/cpu.h>
#include<platform.h>
#include<irqflags.h>
#include"irq-private.h"

static uint64_t irq_route_mask;
static spinlock irq_route_lock=spinlock_initiator;

/* Polling paths may consume status first, so isolated misses are normal. */
static void irq_note_unhandled(struct irq_desc *d, unsigned int irq, uint64_t hwirq,
			       bool handled)
{
	d->window++;
	if (unlikely(!handled)) {
		d->unhandled++;
		if (!d->unhandled_reported) {
			d->unhandled_reported = true;
			spurious_reported = true;
			/* A handler finding nothing raced its status; no handler means loss. */
			if (__atomic_load_n(&d->actions, __ATOMIC_ACQUIRE))
				log_debug("unclaimed irq %u (hwirq %" FMT_U64 ")", irq, hwirq);
			else
				log_warn("unclaimed irq %u (hwirq %" FMT_U64 ")", irq, hwirq);
		}
	}
	if (likely(d->window < IRQ_UNHANDLED_WINDOW))
		return;
	if (d->unhandled > IRQ_UNHANDLED_LIMIT) {
		log_warn("irq %u (hwirq %" FMT_U64 "): nobody cared, disabling it", irq, hwirq);
		d->enabled = false;
		if (d->data.chip && d->data.chip->disable)
			d->data.chip->disable(&d->data);
	}
	d->window = 0;
	d->unhandled = 0;
}

static void irq_synchronize(struct irq_desc*d){
	while(__atomic_load_n(&d->readers,__ATOMIC_ACQUIRE))cpu_relax();
}

bool irq_action_synchronize_reap(struct irq_desc*d,struct irq_action*a){
	uintn_t flags;
	bool reaped;
	irq_synchronize(d);
	flags=spinlock_lock_irqsave(&irq_action_lock);
	a->reclaimable=true;
	reaped=irq_action_reap(a);
	irq_reap_actions_locked();
	spinlock_unlock_irqrestore(&irq_action_lock,flags);
	return reaped;
}

static void irq_actions_synchronize_reap(struct irq_desc*d,struct irq_action*list){
	struct irq_action*a,*next;
	uintn_t flags;
	irq_synchronize(d);
	flags=spinlock_lock_irqsave(&irq_action_lock);
	for(a=list;a;){
		next=__atomic_load_n(&a->next,__ATOMIC_ACQUIRE);
		a->reclaimable=true;
		a=next;
	}
	irq_reap_actions_locked();
	spinlock_unlock_irqrestore(&irq_action_lock,flags);
}

bool irq_action_unlink(struct irq_desc*d,struct irq_action*target){
	struct irq_action*a,*prev=NULL;
	for(a=__atomic_load_n(&d->actions,__ATOMIC_ACQUIRE);a;
		prev=a,a=__atomic_load_n(&a->next,__ATOMIC_ACQUIRE)){
		if(a!=target)continue;
		a->retired=true;
		if(prev)__atomic_store_n(&prev->next,a->next,__ATOMIC_RELEASE);
		else __atomic_store_n(&d->actions,a->next,__ATOMIC_RELEASE);
		return true;
	}
	return false;
}

int irq_unregister_handler(unsigned irq,irq_handler fn,void*arg){
	struct irq_action*a;
	uintn_t flags;
	bool last=false;
	if(unlikely(!irq_number_valid(irq)||!fn))RET(EINVAL);
	flags=spinlock_lock_irqsave(&irq_action_lock);
	for(
		a=__atomic_load_n(&irqs[irq].actions,__ATOMIC_ACQUIRE);a;
		a=__atomic_load_n(&a->next,__ATOMIC_ACQUIRE)
	){
		if(__atomic_load_n(&a->fn,__ATOMIC_ACQUIRE)!=fn||a->arg!=arg)continue;
		if(!irq_action_unlink(&irqs[irq],a))continue;
		last=__atomic_load_n(&irqs[irq].actions,__ATOMIC_ACQUIRE)==NULL;
		spinlock_unlock_irqrestore(&irq_action_lock,flags);
		if(last)irq_disable(irq);
		(void)irq_action_synchronize_reap(&irqs[irq],a);
		return 0;
	}
	spinlock_unlock_irqrestore(&irq_action_lock,flags);
	return ENOENT;
}

int irq_unregister(unsigned irq){
	struct irq_action*a,*next,*retired;
	uintn_t flags;
	if(unlikely(!irq_number_valid(irq)))RET(EINVAL);
	irq_disable(irq);
	flags=spinlock_lock_irqsave(&irq_action_lock);
	retired=__atomic_exchange_n(&irqs[irq].actions,NULL,__ATOMIC_ACQ_REL);
	a=retired;
	while(a){
		next=__atomic_load_n(&a->next,__ATOMIC_ACQUIRE);
		a->retired=true;
		a=next;
	}
	spinlock_unlock_irqrestore(&irq_action_lock,flags);
	irq_actions_synchronize_reap(&irqs[irq],retired);
	return 0;
}

void irq_enable(unsigned irq){
	irq_data*data;
	if(unlikely(!irq_number_valid(irq)||!irq_is_ready()||!(data=irq_get_data(irq))||data->allocating))return;
	if (!irq_domain_admits(data->domain))
		return;
	if (data->chip && data->chip->set_enabled_checked) {
		(void)irq_set_enabled_checked(irq, true);
		return;
	}
	irqs[irq].enabled=true;
	if(data->chip&&data->chip->enable)data->chip->enable(data);
}

void irq_disable(unsigned irq){
	irq_data*data;
	if(unlikely(!irq_number_valid(irq)))return;
	data = irq_get_data(irq);
	if (data && data->chip && data->chip->set_enabled_checked) {
		(void)irq_set_enabled_checked(irq, false);
		return;
	}
	irqs[irq].enabled=false;
	if((data=irq_get_data(irq))&&data->chip&&data->chip->disable)
		data->chip->disable(data);
}

int irq_get_irqchip_state(unsigned irq,irqchip_irq_state which,bool*state){
	if(!state||!irq_number_valid(irq))return EINVAL;
	irq_data*data=irq_get_data(irq);
	if(!data||data->allocating)return ENXIO;
	if(!data->chip||!data->chip->get_state)return ENOTSUP;
	uintn_t flags=irq_save();
	int result=data->chip->get_state(data,which,state);
	irq_restore(flags);
	return result;
}

int irq_set_irqchip_state(unsigned irq,irqchip_irq_state which,bool state){
	if(!irq_number_valid(irq))return EINVAL;
	irq_data*data=irq_get_data(irq);
	if(!data||data->allocating)return ENXIO;
	if(!data->chip||!data->chip->set_state)return ENOTSUP;
	uintn_t flags=irq_save();
	int result=data->chip->set_state(data,which,state);
	irq_restore(flags);
	return result;
}

int irq_set_enabled_checked(unsigned int irq, bool enabled)
{
	irq_data *data;
	int r;

	if (!irq_number_valid(irq) || !irq_is_ready())
		return EINVAL;
	data = irq_get_data(irq);
	if (!data || (enabled && (data->allocating || !irq_domain_admits(data->domain))))
		return ENXIO;
	if (!data->chip || (!data->chip->set_enabled_checked && !data->chip->set_state))
		return ENOTSUP;
	irqs[irq].enabled = enabled;
	if (data->chip->set_enabled_checked)
		r = data->chip->set_enabled_checked(data, enabled);
	else
		r = irq_set_irqchip_state(irq, IRQCHIP_STATE_MASKED, !enabled);
	if (r && enabled)
		irqs[irq].enabled = false;
	return r < 0 ? -r : r;
}

int irq_set_type(unsigned irq,irq_type type){
	irq_data*data;
	bool invalid;
	int r;
	if(unlikely(!irq_number_valid(irq)))RET(EINVAL);
	invalid=type!=IRQ_TYPE_EDGE_RISING&&type!=IRQ_TYPE_EDGE_FALLING&&type!=IRQ_TYPE_EDGE_BOTH&&type!=IRQ_TYPE_LEVEL_HIGH&&type!=IRQ_TYPE_LEVEL_LOW;
	if(unlikely(invalid))RET(EINVAL);
	if(unlikely(!(data=irq_get_data(irq))||data->allocating))RET(ENXIO);
	if(unlikely(!data->chip||!data->chip->set_type))RET(ENOTSUP);
	r=data->chip->set_type(data,type);
	if(!r)data->type=type;
	return r;
}

int irq_set_affinity(unsigned irq,uint64_t cpu_mask){
	irq_data*data;
	irq_chip*chip;
	uint64_t routed;
	int result;
	uint64_t effective;
	uint64_t previous;
	if(unlikely(!irq_number_valid(irq)||!cpu_mask)){
		return EINVAL;
	}
	spinlock_lock(&irq_route_lock);
	if(unlikely(!irq_domain_reader_enter_irq(irq,&data))){
		result=ENXIO;
		spinlock_unlock(&irq_route_lock);
		return result;
	}
	if(data->flags&IRQ_DATA_PER_CPU){
		result=ENOTSUP;
		goto out_locked;
	}
	chip=__atomic_load_n(&data->chip,__ATOMIC_ACQUIRE);
	if(unlikely(!chip||!chip->set_affinity)){
		result=ENOTSUP;
		goto out_locked;
	}
	routed=__atomic_load_n(&irq_route_mask,__ATOMIC_ACQUIRE);
	effective=cpu_mask;
	if(routed){
		effective&=routed;
		if(!effective)effective=routed;
	}
	previous=data->requested_affinity;
	result=chip->set_affinity(data,effective);
	if(result)data->requested_affinity=previous;
	else data->requested_affinity=cpu_mask;
	out_locked:
	irq_domain_reader_exit();
	spinlock_unlock(&irq_route_lock);
	return result;
}

bool irq_dispatch_actions(struct irq_desc*d,unsigned int irq){
	struct irq_action*a;
	irq_handler fn;
	bool handled=false;
	if(unlikely(!d))return false;
	__atomic_add_fetch(&d->readers,1,__ATOMIC_ACQUIRE);
	if(likely(d->enabled))for(
		a=__atomic_load_n(&d->actions,__ATOMIC_ACQUIRE);a;
		a=__atomic_load_n(&a->next,__ATOMIC_ACQUIRE)
	){
		fn=__atomic_load_n(&a->fn,__ATOMIC_ACQUIRE);
		if(fn&&fn(irq,a->arg)){
			a->count++;
			handled=true;
		}
	}
	__atomic_sub_fetch(&d->readers,1,__ATOMIC_RELEASE);
	return handled;
}

unsigned irq_route_all(uint64_t cpu_mask){
	unsigned moved=0;
	spinlock_lock(&irq_route_lock);
	__atomic_store_n(&irq_route_mask,cpu_mask,__ATOMIC_RELEASE);
	if(!cpu_mask){
		spinlock_unlock(&irq_route_lock);
		return 0;
	}
	irq_domain_reader_enter();
	for(unsigned irq=0;irq<IRQ_COUNT;irq++){
		irq_data*data;
		irq_chip*chip;
		uint64_t effective;
		if(!irq_domain_reader_enter_irq(irq,&data))continue;
		if(data->flags&IRQ_DATA_PER_CPU){
			irq_domain_reader_exit();
			continue;
		}
		chip=__atomic_load_n(&data->chip,__ATOMIC_ACQUIRE);
		if(!chip||!chip->set_affinity){
			irq_domain_reader_exit();
			continue;
		}
		effective=data->requested_affinity&cpu_mask;
		if(!effective)effective=cpu_mask;
		if(!chip->set_affinity(data,effective))moved++;
		irq_domain_reader_exit();
	}
	irq_domain_reader_exit();
	spinlock_unlock(&irq_route_lock);
	return moved;
}

unsigned irq_route_restore(uint64_t fallback_mask){
	unsigned moved=0;
	spinlock_lock(&irq_route_lock);
	irq_domain_reader_enter();
	for(unsigned irq=0;irq<IRQ_COUNT;irq++){
		irq_data*data;
		irq_chip*chip;
		uint64_t effective;
		if(!irq_domain_reader_enter_irq(irq,&data))continue;
		if(data->flags&IRQ_DATA_PER_CPU){
			irq_domain_reader_exit();
			continue;
		}
		chip=__atomic_load_n(&data->chip,__ATOMIC_ACQUIRE);
		if(!chip||!chip->set_affinity){
			irq_domain_reader_exit();
			continue;
		}
		effective=data->requested_affinity?:fallback_mask;
		if(effective&& !chip->set_affinity(data,effective))moved++;
		irq_domain_reader_exit();
	}
	irq_domain_reader_exit();
	__atomic_store_n(&irq_route_mask,0,__ATOMIC_RELEASE);
	spinlock_unlock(&irq_route_lock);
	return moved;
}

uint64_t irq_route_current(void){
	return __atomic_load_n(&irq_route_mask,__ATOMIC_ACQUIRE);
}

void irq_route_new(unsigned irq){
	irq_data*data;
	irq_chip*chip;
	uint64_t cpu_mask;
	uint64_t effective;
	spinlock_lock(&irq_route_lock);
	cpu_mask=__atomic_load_n(&irq_route_mask,__ATOMIC_ACQUIRE);
	if(cpu_mask&&irq_domain_reader_enter_irq(irq,&data)){
		if(!(data->flags&IRQ_DATA_PER_CPU)&&
			(chip=__atomic_load_n(&data->chip,__ATOMIC_ACQUIRE))&&
			chip->set_affinity){
			effective=data->requested_affinity&cpu_mask;
			if(!effective)effective=cpu_mask;
			(void)chip->set_affinity(data,effective);
		}
		irq_domain_reader_exit();
	}
	spinlock_unlock(&irq_route_lock);
}

uint64_t irq_count(void){
	return irqs_total;
}

void irq_account_local(void){
	__atomic_add_fetch(&irqs_total,1,__ATOMIC_RELAXED);
}

bool irq_dispatch_domain(irq_domain*root,uint64_t hwirq,uint64_t token){
	unsigned irq;
	struct irq_desc*d;
	bool handled=false;
	if(unlikely(!root||hwirq==UINT64_MAX))return false;
	__atomic_add_fetch(&irq_domain_readers,1,__ATOMIC_SEQ_CST);
	irq=irq_find_mapping_hierarchy(root,hwirq);
	if(unlikely(!irq_number_valid(irq))){
		irq_data raw={
			.hwirq=hwirq,
			.chip=root->chip,
			.domain=root,
			.chip_data=root->host_data,
		};
		irqs_spurious++;
		if(root->chip&&root->chip->disable)root->chip->disable(&raw);
		if(root->chip&&root->chip->ack_irq)root->chip->ack_irq(&raw);
		if(root->chip&&root->chip->eoi)root->chip->eoi(&raw,token);
		__atomic_sub_fetch(&irq_domain_readers,1,__ATOMIC_SEQ_CST);
		return false;
	}
	irqs_total++;
	d=&irqs[irq];
	d->count++;
	cpu*current=cpu_get_current();
	uint64_t*counts=current&&current->index<IRQ_STAT_CPU_COUNT?
		__atomic_load_n(&irq_cpu_counts[current->index],__ATOMIC_ACQUIRE):NULL;
	if(likely(counts))__atomic_add_fetch(&counts[irq],1,__ATOMIC_RELAXED);
	if(d->data.chip&&d->data.chip->ack_irq)d->data.chip->ack_irq(&d->data);
	handled=irq_dispatch_actions(d,irq);
	if (unlikely(!handled))
		irqs_spurious++;
	if (unlikely(!d->enabled)) {
		/* A disabled line raced its mask; keep it masked without blaming it. */
		if (!handled && d->data.chip && d->data.chip->disable)
			d->data.chip->disable(&d->data);
	} else {
		irq_note_unhandled(d, irq, hwirq, handled);
	}
	if(likely(d->data.chip&&d->data.chip->eoi))d->data.chip->eoi(&d->data,token);
	__atomic_sub_fetch(&irq_domain_readers,1,__ATOMIC_SEQ_CST);
	return handled;
}

void irq_handle(cpu_context*ctx){
	uint64_t token,hwirq;
	cpu*current;
	cpu_context*outer;
	if(unlikely(kern_panic_in_progress()))
		kern_panic_stop_peer();
	if(unlikely(__atomic_load_n(&panic_stop,__ATOMIC_ACQUIRE)))cpu_freeze();
	if(unlikely(!primary_chip||!primary_chip->ack)){
		arch_local_irq_disable();
		return;
	}
	token=primary_chip->ack(primary_chip);
	if(primary_chip->irq_to_hwirq)
		hwirq=primary_chip->irq_to_hwirq(primary_chip,token);
	else hwirq=token;
	if(unlikely(hwirq==UINT64_MAX))return;
	/* What the handlers broke into, for one that samples it; an interrupt inside another puts it back. */
	current=cpu_get_current();
	outer=current?current->irq_frame:NULL;
	if(current)current->irq_frame=ctx;
	(void)irq_dispatch_domain(primary_domain,hwirq,token);
	if(current)current->irq_frame=outer;
}

bool irq_stat_next(unsigned int *cursor, irq_stat *out)
{
	if (unlikely(!cursor || !out))
		return false;
	for (; *cursor < IRQ_COUNT; (*cursor)++) {
		unsigned int i = *cursor;
		struct irq_action *a = __atomic_load_n(&irqs[i].actions, __ATOMIC_ACQUIRE);

		if (!a)
			continue;
		*out = (irq_stat) {
			.irq = i,
			.hwirq = irqs[i].data.hwirq,
			.count = __atomic_load_n(&irqs[i].count, __ATOMIC_RELAXED),
			.enabled = __atomic_load_n(&irqs[i].enabled, __ATOMIC_RELAXED),
			.name = a->name,
			.chip = irqs[i].data.chip&&irqs[i].data.chip->name?
				irqs[i].data.chip->name:"unknown",
			.type = irqs[i].data.type,
		};
		for(unsigned cpu=0;cpu<IRQ_STAT_CPU_COUNT;cpu++){
			uint64_t*counts=__atomic_load_n(&irq_cpu_counts[cpu],__ATOMIC_ACQUIRE);
			out->cpu_count[cpu]=counts?__atomic_load_n(&counts[i],__ATOMIC_RELAXED):0;
		}
		(*cursor)++;
		return true;
	}
	return false;
}

void irq_dump(void){
	log_info("%"FMT_U64" interrupts serviced, %"FMT_U64" spurious",irqs_total,irqs_spurious);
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
