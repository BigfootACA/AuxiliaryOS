/*
 *
 * Copyright (C) 2023 BigfootACA <bigfoot@classfun.cn>
 *
 * SPDX-License-Identifier: LGPL-3.0-or-later
 *
 * Interrupt dispatch
 *
 * The table between an interrupt controller and the handlers that want its
 * lines. See include/kernel/irq.h for what a handler may and may not do.
 *
 */

#define TAG "irq"
#include<defines.h>
#include<assert.h>
#include<errno.h>
#include<limits.h>
#include<stdint.h>
#include<stddef.h>
#include<stdbool.h>
#include<string.h>
#include<kernel/log.h>
#include<kernel/kernel.h>
#include<kernel/context.h>
#include<kernel/irq.h>
#include<kernel/spinlock.h>
#include<platform.h>

// PSTATE.I, the interrupt mask bit inside DAIF
#define DAIF_IRQ_BIT BIT(7)

/* Keep registration allocation-free so it remains usable during bring-up. */
#define IRQ_ACTION_COUNT 128

struct irq_action{
	irq_handler fn;
	void*arg;
	const char*name;
	uint64_t count;
	struct irq_action*next;
	bool allocated;
};

struct irq_desc{
	struct irq_action*actions;
	uint64_t count;
	bool enabled;
};

static struct irq_desc irqs[IRQ_COUNT];
static struct irq_action irq_actions[IRQ_ACTION_COUNT];
static spinlock irq_action_lock=spinlock_initiator;
static irq_chip*chip=NULL;
static uint64_t irqs_total=0;
/*
 * A line nobody claims is reported once and then counted silently. A stuck
 * level triggered interrupt fires again the instant it is unmasked, so
 * logging every occurrence would bury the machine rather than help debug it.
 */
static uint64_t irqs_spurious=0;
static bool spurious_reported=false;

uintn_t irq_save(void){
	uintn_t flags=arm_read_daif();
	arm_disable_irq();
	return flags;
}

void irq_restore(uintn_t flags){
	arm_write_daif(flags);
}

bool irq_enabled(void){
	return (arm_read_daif()&DAIF_IRQ_BIT)==0;
}

void irq_set_chip(irq_chip*c){
	if(unlikely(!c))return;
	if(unlikely(chip)){
		log_warn("an interrupt controller is already installed");
		return;
	}
	chip=c;
	log_info("interrupt controller: %s",c->name?:"(unnamed)");
}

bool irq_is_ready(void){
	return chip!=NULL;
}

void irq_init_cpu(void){
	if(unlikely(!chip||!chip->init_cpu))return;
	chip->init_cpu();
	/*
	 * Lines claimed before this cpu existed have to be enabled on it too.
	 * Every per cpu interrupt, the timer above all, lives in this range
	 * and is banked per cpu in the controller.
	 */
	if(chip->enable)for(unsigned i=0;i<IRQ_SPI_BASE;i++)
		if(irqs[i].enabled)chip->enable(i);
}

int irq_register(unsigned irq,irq_handler fn,void*arg,const char*name){
	struct irq_action*a,*free_action=NULL;
	uintn_t flags;
	if(unlikely(irq>=IRQ_COUNT||!fn))RET(EINVAL);
	if(unlikely(!irq_is_ready()))RET(ENODEV);
	flags=spinlock_lock_irqsave(&irq_action_lock);
	for(a=irqs[irq].actions;a;a=a->next)if(a->fn==fn&&a->arg==arg){
		spinlock_unlock_irqrestore(&irq_action_lock,flags);
		RET(EEXIST);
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
	/* Publish fn before linking the immutable action into the live list. */
	__atomic_store_n(&free_action->fn,fn,__ATOMIC_RELEASE);
	__atomic_store_n(&irqs[irq].actions,free_action,__ATOMIC_RELEASE);
	spinlock_unlock_irqrestore(&irq_action_lock,flags);
	log_debug("claimed irq %u for %s",irq,name?:"(unnamed)");
	return 0;
}

int irq_unregister_handler(unsigned irq,irq_handler fn,void*arg){
	struct irq_action*a,*prev=NULL;
	uintn_t flags;
	bool last=false;
	if(unlikely(irq>=IRQ_COUNT||!fn))RET(EINVAL);
	flags=spinlock_lock_irqsave(&irq_action_lock);
	for(a=__atomic_load_n(&irqs[irq].actions,__ATOMIC_ACQUIRE);a;
		prev=a,a=a->next){
		if(a->fn!=fn||a->arg!=arg)continue;
		/* Hide the callback before unlinking it from the live list. */
		__atomic_store_n(&a->fn,NULL,__ATOMIC_RELEASE);
		if(prev)__atomic_store_n(&prev->next,a->next,__ATOMIC_RELEASE);
		else __atomic_store_n(&irqs[irq].actions,a->next,__ATOMIC_RELEASE);
		last=__atomic_load_n(&irqs[irq].actions,__ATOMIC_ACQUIRE)==NULL;
		spinlock_unlock_irqrestore(&irq_action_lock,flags);
		if(last)irq_disable(irq);
		return 0;
	}
	spinlock_unlock_irqrestore(&irq_action_lock,flags);
	return ENOENT;
}

int irq_unregister(unsigned irq){
	struct irq_action*a,*next;
	uintn_t flags;
	if(unlikely(irq>=IRQ_COUNT))RET(EINVAL);
	irq_disable(irq);
	flags=spinlock_lock_irqsave(&irq_action_lock);
	a=__atomic_exchange_n(&irqs[irq].actions,NULL,__ATOMIC_ACQ_REL);
	while(a){
		next=a->next;
		__atomic_store_n(&a->fn,NULL,__ATOMIC_RELEASE);
		a=next;
	}
	spinlock_unlock_irqrestore(&irq_action_lock,flags);
	return 0;
}

void irq_enable(unsigned irq){
	if(unlikely(irq>=IRQ_COUNT||!irq_is_ready()))return;
	irqs[irq].enabled=true;
	if(likely(chip&&chip->enable))chip->enable(irq);
}

void irq_disable(unsigned irq){
	if(unlikely(irq>=IRQ_COUNT))return;
	irqs[irq].enabled=false;
	if(likely(chip&&chip->disable))chip->disable(irq);
}

int irq_set_type(unsigned irq,irq_type type){
	if(unlikely(irq>=IRQ_COUNT))RET(EINVAL);
	if(unlikely(
		type!=IRQ_TYPE_EDGE_RISING&&type!=IRQ_TYPE_EDGE_FALLING&&
		type!=IRQ_TYPE_EDGE_BOTH&&type!=IRQ_TYPE_LEVEL_HIGH&&
		type!=IRQ_TYPE_LEVEL_LOW
	))RET(EINVAL);
	if(unlikely(!chip))RET(ENODEV);
	if(unlikely(!chip->set_type))RET(ENOTSUP);
	return chip->set_type(irq,type);
}

int irq_set_affinity(unsigned irq,uint64_t cpu_mask){
	if(unlikely(irq>=IRQ_COUNT||!cpu_mask))RET(EINVAL);
	if(unlikely(!chip))RET(ENODEV);
	if(unlikely(!chip->set_affinity))RET(ENOTSUP);
	return chip->set_affinity(irq,cpu_mask);
}

uint64_t irq_count(void){
	return irqs_total;
}

void irq_handle(cpu_context*ctx){
	unsigned irq;
	struct irq_desc*d;
	struct irq_action*a;
	irq_handler fn;
	bool handled=false;
	(void)ctx;
	/* A panic CPU may freeze while owning locks. No other CPU may run on. */
	if(unlikely(__atomic_load_n(&panic_stop,__ATOMIC_ACQUIRE)))cpu_freeze();
	if(unlikely(!chip||!chip->ack)){
		/*
		 * An interrupt with no controller to acknowledge it would fire
		 * again immediately and wedge the cpu in a loop the vector can
		 * never leave. Mask it and carry on.
		 */
		arm_disable_irq();
		return;
	}
	/*
	 * One interrupt per exception. The controller reasserts the line if
	 * another is pending, so a loop here would only starve the interrupted
	 * task of its chance to make progress.
	 */
	irq=chip->ack();
	if(unlikely(irq>=IRQ_COUNT))return;
	irqs_total++;
	d=&irqs[irq];
	d->count++;
	if(likely(d->enabled)){
		for(a=__atomic_load_n(&d->actions,__ATOMIC_ACQUIRE);a;
			a=__atomic_load_n(&a->next,__ATOMIC_ACQUIRE)){
			fn=__atomic_load_n(&a->fn,__ATOMIC_ACQUIRE);
			if(fn&&fn(irq,a->arg)){
				a->count++;
				handled=true;
			}
		}
	}
	if(unlikely(!handled)){
		irqs_spurious++;
		if(!spurious_reported){
			spurious_reported=true;
			log_warn("unclaimed irq %u, masking it",irq);
		}
		// nothing will ever service it, so stop it firing
		d->enabled=false;
		if(chip->disable)chip->disable(irq);
	}
	if(likely(chip->eoi))chip->eoi(irq);
}

void irq_dump(void){
	unsigned i;
	struct irq_action*a;
	log_verb(
		"%"FMT_U64" interrupts serviced, %"FMT_U64" spurious",
		irqs_total,irqs_spurious
	);
	for(i=0;i<IRQ_COUNT;i++){
		if(!(a=__atomic_load_n(&irqs[i].actions,__ATOMIC_ACQUIRE)))continue;
		for(;a;a=__atomic_load_n(&a->next,__ATOMIC_ACQUIRE))log_verb(
			"  irq %u %s: %"FMT_U64" handled / %"FMT_U64" total (%s)",
			i,a->name?:"(unnamed)",a->count,irqs[i].count,
			irqs[i].enabled?"enabled":"disabled"
		);
	}
}
