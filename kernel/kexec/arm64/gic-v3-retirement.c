/* SPDX-License-Identifier: LGPL-3.0-or-later */

#define TAG "gic-retirement"
#include"gic-v3-retirement-private.h"

static gic_v3_retirement*prepared_controller;

static void release_context(gic_v3_retirement*context){
	if(context&&!__atomic_sub_fetch(&context->refs,1,__ATOMIC_ACQ_REL))free(context);
}

static int prepare_dma(device_handoff_participant*participant,void**prepared){
	(void)participant;
	gic_v3_retirement*context=zalloc(sizeof(*context));
	if(!context)return ENOMEM;
	context->refs=1;
	*prepared=context;
	int error=gic_v3_retirement_collect(context);
	if(error)return error;
	if(__atomic_load_n(&prepared_controller,__ATOMIC_ACQUIRE))return EBUSY;
	__atomic_store_n(&prepared_controller,context,__ATOMIC_RELEASE);
	return 0;
}

static int drain_dma(device_handoff_participant*participant,void*prepared){
	(void)participant;
	return gic_v3_retirement_drain(prepared);
}

static void rollback_dma(device_handoff_participant*participant,void*prepared){
	(void)participant;
	(void)prepared;
	/* Drain only observes queues; every live controller remains enabled. */
}

static void release_dma(device_handoff_participant*participant,void*prepared){
	(void)participant;
	gic_v3_retirement*context=prepared;
	if(__atomic_load_n(&prepared_controller,__ATOMIC_ACQUIRE)==context)
		__atomic_store_n(&prepared_controller,NULL,__ATOMIC_RELEASE);
	release_context(context);
}

static int stop_dma(device_handoff_participant*participant,void*prepared){
	(void)participant;
	gic_v3_retirement*context=prepared;
	int error=gic_v3_retirement_stop_memory(context);
	if(error)return error;
	__atomic_store_n(&context->controller->dma_stopped,true,__ATOMIC_RELEASE);
	if((error=dma_shutdown_unmap(context->controller)))return error;
	for(unsigned i=0;i<context->its_count;i++){
		__atomic_store_n(&context->its_devices[i]->dma_stopped,true,__ATOMIC_RELEASE);
		if((error=dma_shutdown_unmap(context->its_devices[i])))return error;
	}
	log_info("stopped %u ITS engines and %u LPI redistributors",context->its_count,context->redistributor_count);
	return 0;
}

static bool owns_dma(device_handoff_participant*participant,void*prepared,device*owner){
	(void)participant;
	const gic_v3_retirement*context=prepared;
	if(!context)return false;
	if(owner==context->controller)return true;
	for(unsigned i=0;i<context->its_count;i++)if(owner==context->its_devices[i])return true;
	return false;
}

static const device_handoff_ops dma_ops={
	.prepare=prepare_dma,
	.drain=drain_dma,
	.rollback=rollback_dma,
	.release=release_dma,
	.stop=stop_dma,
	.owns_dma=owns_dma,
};

static device_handoff_participant dma_participant={
	.name="gic-v3-memory",
	.ops=&dma_ops,
	.phase=DEVICE_HANDOFF_INTERRUPT_TRANSLATOR,
};

static void release_irq(irq_retirement_state*state){
	release_context(state->context);
}

static int capture_irq(irq_retirement_state*state){
	irq_domain*primary=irq_get_primary_domain();
	if(!primary||!primary->chip||strcmp(primary->chip->name,"gic-v3"))return ENOTSUP;
	gic_v3_retirement*context=__atomic_load_n(&prepared_controller,__ATOMIC_ACQUIRE);
	if(!context||context->primary!=primary)return ENODEV;
	__atomic_add_fetch(&context->refs,1,__ATOMIC_RELAXED);
	state->primary=primary;
	state->context=context;
	state->release=release_irq;
	state->stop=gic_v3_retirement_stop_irqs;
	return 0;
}

static irq_retirement_provider irq_provider={.name="gic-v3",.capture=capture_irq};

static int register_retirement(void){
	irq_domain*primary=irq_get_primary_domain();
	if(!primary||!primary->chip||strcmp(primary->chip->name,"gic-v3"))return 0;
	int error=irq_retirement_register(&irq_provider);
	if(error)return error;
	return device_handoff_register(&dma_participant);
}

REGISTER_TASK_INIT(register_retirement);
