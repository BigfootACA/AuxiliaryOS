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
#include<platform.h>

// PSTATE.I, the interrupt mask bit inside DAIF
#define DAIF_IRQ_BIT BIT(7)

struct irq_desc{
	irq_handler fn;
	void*arg;
	const char*name;
	uint64_t count;
	bool enabled;
};

static struct irq_desc irqs[IRQ_COUNT];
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
	if(unlikely(irq>=IRQ_COUNT||!fn))RET(EINVAL);
	if(unlikely(irqs[irq].fn))RET(EBUSY);
	irqs[irq].arg=arg;
	irqs[irq].name=name;
	irqs[irq].count=0;
	irqs[irq].enabled=false;
	// publish the handler last, it is what makes the entry live
	mem_barrier();
	irqs[irq].fn=fn;
	log_debug("claimed irq %u for %s",irq,name?:"(unnamed)");
	return 0;
}

int irq_unregister(unsigned irq){
	if(unlikely(irq>=IRQ_COUNT))RET(EINVAL);
	irq_disable(irq);
	irqs[irq].fn=NULL;
	irqs[irq].arg=NULL;
	irqs[irq].name=NULL;
	return 0;
}

void irq_enable(unsigned irq){
	if(unlikely(irq>=IRQ_COUNT))return;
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

uint64_t irq_count(void){
	return irqs_total;
}

void irq_handle(cpu_context*ctx){
	unsigned irq;
	struct irq_desc*d;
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
	if(likely(d->fn&&d->enabled)){
		d->fn(irq,d->arg);
	}else{
		irqs_spurious++;
		if(!spurious_reported){
			spurious_reported=true;
			log_warn("unclaimed irq %u, masking it",irq);
		}
		// nothing will ever service it, so stop it firing
		if(chip->disable)chip->disable(irq);
	}
	if(likely(chip->eoi))chip->eoi(irq);
}

void irq_dump(void){
	unsigned i;
	log_verb(
		"%"FMT_U64" interrupts serviced, %"FMT_U64" spurious",
		irqs_total,irqs_spurious
	);
	for(i=0;i<IRQ_COUNT;i++){
		if(!irqs[i].fn)continue;
		log_verb(
			"  irq %u %s: %"FMT_U64" (%s)",
			i,irqs[i].name?:"(unnamed)",irqs[i].count,
			irqs[i].enabled?"enabled":"disabled"
		);
	}
}
