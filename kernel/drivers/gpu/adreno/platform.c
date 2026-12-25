/* SPDX-License-Identifier: GPL-2.0-only */

#define TAG "adreno"
#include"platform.h"
#include<errno.h>
#include<stdlib.h>
#include<string.h>
#include<libfdt.h>
#include<kernel/core/sections.h>
#include<kernel/tests/selftest.h>

static char zap_override[128];
static adreno_platform*active_gpu;
const char*adreno_zap_override(void){return zap_override;}
REGISTER_CMDLINE(adreno_zap){
	.key="adreno_zap=",.type=cmd_cb_str,.target.ptr=zap_override,.val_len=sizeof(zap_override),
};

static int probe_check(device*dev){
	adreno_dt_binding binding;
	bool gmu=!strcmp(dev->driver->id,"adreno-gmu");
	int error=gmu?
		adreno_dt_gmu_check(&dev->of):adreno_dt_parse(&dev->of,&binding);
	if(error){
		spinlock_lock(&dev->lock);
		dev->status=DEVICE_FAILED;
		spinlock_unlock(&dev->lock);
		if(error==ENODEV)
			dev_info(dev,"GPU generation is not supported; using software rendering");
		else if(gmu&&error==ENOENT)
			dev_info(dev,"no GPU owns this GMU");
		else
			dev_err(dev,"invalid GPU binding: %s; "
				"using software rendering",strerror(error));
	}
	if(!error&&!gmu){
		char missing[192];
		error=adreno_firmware_check(dev,binding.info,missing,sizeof(missing));
		if(error==ENOENT){
			spinlock_lock(&dev->lock);
			dev->status=DEVICE_FAILED;
			spinlock_unlock(&dev->lock);
			dev_info(dev,"firmware missing: %s",missing);
		}
	}
	return error;
}
static void report_faults(void*context){
	adreno_platform*gpu=context;
	adreno_exec_report_fault(&gpu->exec);
}
static int native_power(void*context,bool on){
	adreno_platform*gpu=context;
	return gpu->config.info->backend->platform->power(context,on);
}
static int native_secure(void*context){
	adreno_platform*gpu=context;
	return gpu->config.info->backend->platform->secure_init(context);
}
static int native_zap(void*context,bool on){
	adreno_platform*gpu=context;
	return gpu->config.info->backend->platform->zap(context,on);
}
static int native_reset(void*context){
	adreno_platform*gpu=context;
	return gpu->config.info->backend->platform->reset(context);
}
static const adreno_exec_ops native_ops={
	.power=native_power,.secure_init=native_secure,.zap=native_zap,
	.reset=native_reset,.release=adreno_native_release,
	.report_faults=report_faults,
};
void adreno_platform_configure(adreno_platform*gpu){
	gpu->config=(adreno_exec_config){.ops=&native_ops,.context=gpu,.info=gpu->binding.info,
		.hwcg=gpu->binding.info->hwcg_data!=NULL,.checkpoints=cmdline_lookup("adreno_checkpoints")>=0};
}
static int lifecycle_stop(adreno_platform*gpu){return adreno_exec_stop(&gpu->exec);}
static int lifecycle_abort(adreno_platform*gpu){return adreno_exec_abort(&gpu->exec);}
static int lifecycle_start(adreno_platform*gpu){return adreno_exec_start(&gpu->exec);}
static bool lifecycle_registered(adreno_platform*gpu){return adreno_gfx2d_registered(&gpu->exec);}
static int lifecycle_unregister(adreno_platform*gpu){return adreno_gfx2d_unregister(&gpu->exec);}
static int lifecycle_publish(adreno_platform*gpu){return adreno_gfx2d_register(&gpu->exec,gpu->dev);}
static const adreno_lifecycle_ops lifecycle_ops={
	.stop=lifecycle_stop,.abort=lifecycle_abort,.start=lifecycle_start,
	.retire=adreno_aliases_retire,.restore=adreno_aliases_restore,
	.registered=lifecycle_registered,.unregister=lifecycle_unregister,.publish=lifecycle_publish,
};
static int handoff_prepare(device_handoff_participant*participant,void**prepared){
	*prepared=participant->context;
	return 0;
}
static int handoff_drain(device_handoff_participant*participant,void*prepared){
	adreno_platform*gpu=prepared;
	int error;
	(void)participant;
	const adreno_lifecycle_ops*ops=gpu->lifecycle;
	gpu->was_running=gpu->exec.state==ADRENO_EXEC_RUNNING;
	gpu->was_registered=ops->registered(gpu);
	gpu->drain_stage=ADRENO_DRAIN_STOPPING;
	if((error=ops->unregister(gpu)))return error;
	if((error=ops->stop(gpu)))return error;
	gpu->drain_stage=ADRENO_DRAIN_RETIRING;
	if((error=ops->retire(gpu)))return error;
	gpu->drain_stage=ADRENO_DRAIN_DONE;
	return error;
}
static void handoff_rollback(device_handoff_participant*participant,void*prepared){
	adreno_platform*gpu=prepared;
	const adreno_lifecycle_ops*ops=gpu->lifecycle;
	int error=0;
	(void)participant;
	if(gpu->drain_stage==ADRENO_DRAIN_NONE)return;
	if(gpu->exec.state!=ADRENO_EXEC_RUNNING&&gpu->exec.power_on)error=ops->abort(gpu);
	if(!error&&gpu->drain_stage>=ADRENO_DRAIN_RETIRING)error=ops->restore(gpu);
	if(!error&&__atomic_load_n(&gpu->exec.irq_error,__ATOMIC_ACQUIRE))error=EIO;
	if(!error&&gpu->was_running&&gpu->exec.state!=ADRENO_EXEC_RUNNING)error=ops->start(gpu);
	if(!error&&gpu->was_registered)error=ops->publish(gpu);
	if(error)dev_err(gpu->dev,"Adreno handoff rollback failed: %s",strerror(error));
	else gpu->drain_stage=ADRENO_DRAIN_NONE;
}
static void handoff_release(device_handoff_participant*participant,void*prepared){
	(void)participant;(void)prepared;
}
static bool handoff_owns(device_handoff_participant*participant,void*prepared,device*owner){
	adreno_platform*gpu=prepared;
	(void)participant;
	return owner==gpu->dev||owner==gpu->gmu->dev;
}
static int handoff_stop(device_handoff_participant*participant,void*prepared){
	adreno_platform*gpu=prepared;
	(void)participant;
	if(gpu->drain_stage!=ADRENO_DRAIN_DONE||gpu->exec.power_on)return EBUSY;
	__atomic_store_n(&gpu->dev->dma_stopped,true,__ATOMIC_RELEASE);
	__atomic_store_n(&gpu->gmu->dev->dma_stopped,true,__ATOMIC_RELEASE);
	adreno_handoff_zap(gpu);
	return adreno_native_release(gpu);
}
static const device_handoff_ops handoff_ops={
	.prepare=handoff_prepare,.drain=handoff_drain,.rollback=handoff_rollback,
	.release=handoff_release,.stop=handoff_stop,.owns_dma=handoff_owns,
};
void adreno_handoff_setup(adreno_platform*gpu){
	if(!gpu->lifecycle)gpu->lifecycle=&lifecycle_ops;
	gpu->handoff=(device_handoff_participant){.name=gpu->dev->id,.context=gpu,.ops=&handoff_ops};
}

static bool gpu_irq(unsigned irq,void*context){
	adreno_platform*gpu=context;
	(void)irq;
	/* Fence polling can clear the status before this handler runs; only a line stuck for good counts. */
	return adreno_exec_irq(&gpu->exec);
}
static bool gmu_irq(unsigned irq,void*context){
	adreno_platform*gpu=context;
	(void)irq;
	return gpu->config.info->backend->gmu_irq&&
		gpu->config.info->backend->gmu_irq(&gpu->exec,false);
}
static bool hfi_irq(unsigned irq,void*context){
	adreno_platform*gpu=context;
	(void)irq;
	return gpu->config.info->backend->gmu_irq&&
		gpu->config.info->backend->gmu_irq(&gpu->exec,true);
}
static int irqs(adreno_platform*gpu){
	irq_type type[3];
	int error;
	if((error=of_irq_get(&gpu->dev->of,0,&gpu->irq[0],&type[0])))return error;
	if((error=of_irq_get(&gpu->gmu->dev->of,0,&gpu->irq[1],&type[1])))return error;
	if((error=of_irq_get(&gpu->gmu->dev->of,1,&gpu->irq[2],&type[2])))return error;
	/* a line shared with the GMU keeps the type the tree gives it */
	if(gpu->config.info->backend->irq_pulse&&gpu->irq[0]!=gpu->irq[1]&&gpu->irq[0]!=gpu->irq[2])
		type[0]=IRQ_TYPE_EDGE_RISING;
	irq_handler handlers[]={gpu_irq,hfi_irq,gmu_irq};
	while(gpu->irq_count<3U){
		unsigned i=gpu->irq_count;
		/* the firmware may have fixed the type: a pulse missed for that is found by the recheck */
		if(type[i]!=IRQ_TYPE_NONE&&(error=irq_set_type(gpu->irq[i],type[i]))){
			if(error!=ENOTSUP)return error;
			dev_dbg(gpu->dev,"IRQ %u keeps its trigger type",gpu->irq[i]);
		}
		if((error=irq_register(gpu->irq[i],handlers[i],gpu,"adreno")))return error;
		gpu->irq_count++;
		irq_enable(gpu->irq[i]);
	}
	return 0;
}
static int stop_irqs(adreno_platform*gpu){
	__atomic_store_n(&gpu->exec.irq_wake,false,__ATOMIC_RELEASE);
	irq_handler handlers[]={gpu_irq,hfi_irq,gmu_irq};
	while(gpu->irq_count){
		unsigned i=gpu->irq_count-1U;
		int error;
		irq_disable(gpu->irq[i]);
		if((error=irq_unregister_handler(gpu->irq[i],handlers[i],gpu)))return error;
		gpu->irq_count--;
	}
	return 0;
}
/*
 * A probe that failed after starting the GPU stopped it and cut its power on
 * the way out (gpu_remove() returns 0 only then): neither the GPU nor its GMU
 * masters any more. Mark both DMA-stopped, as the handoff stop does for a
 * running GPU, so the SMMU handoff unmaps the streams this boot created for
 * them instead of keeping them in bypass contexts. Not for a deferred probe,
 * which comes back, nor for one that failed before the GPU was started.
 */
void adreno_failed_probe_stopped(device*dev,device*gmu,int error,bool powered_off){
	if(!dev||error==EPROBE_DEFER||!powered_off)return;
	__atomic_store_n(&dev->dma_stopped,true,__ATOMIC_RELEASE);
	if(gmu)__atomic_store_n(&gmu->dma_stopped,true,__ATOMIC_RELEASE);
	dev_info(dev,"GPU and GMU stopped after the failed probe; their SMMU streams are released at handoff");
}
static int gpu_remove(device*dev){
	adreno_platform*gpu=dev?dev->data:NULL;
	int error;
	if(!gpu)return EINVAL;
	if((error=adreno_gfx2d_unregister(&gpu->exec)))return error;
	if(gpu->handoff.registered&&(error=device_handoff_unregister(&gpu->handoff)))return error;
	if(gpu->initialized){
		error=adreno_exec_stop(&gpu->exec);
		if(error&&gpu->exec.power_on)error=adreno_exec_abort(&gpu->exec);
		if(error)return error;
		if((error=adreno_exec_zap_release(&gpu->exec)))return error;
	}
	if((error=stop_irqs(gpu)))return error;
	if((error=adreno_resources_put(gpu)))return error;
	if(gpu->gmu)gpu->gmu->consumer=NULL;
	if(active_gpu==gpu)active_gpu=NULL;
	memzero(gpu,sizeof(*gpu));
	return 0;
}
static int gpu_probe(device*dev){
	adreno_platform*gpu=dev?dev->data:NULL;
	adreno_dt_binding binding;
	device*gmu;
	const char*stage="DMA views";
	int error;
	if(!gpu||!dev->of.match)return EINVAL;
	if(active_gpu)return EBUSY;
	if((error=adreno_dt_parse(&dev->of,&binding)))return error;
	gmu=device_find_by_node(of_node_get_fdt(&binding.gmu),binding.gmu.node);
	if(!gmu||gmu->status!=DEVICE_STARTED||!gmu->driver||strcmp(gmu->driver->id,"adreno-gmu"))
		return adreno_resource_error(dev,"GMU",
			fdt_get_name(of_node_get_fdt(&binding.gmu),binding.gmu.node,NULL),EPROBE_DEFER);
	memzero(gpu,sizeof(*gpu));
	gpu->dev=dev,gpu->gmu=gmu->data;
	gpu->binding=binding;
	if(gpu->gmu->consumer)return EBUSY;
	gpu->gmu->consumer=dev;
	adreno_platform_configure(gpu);
	char fixed[16],*end;
	if(cmdline_get_value(fixed,sizeof(fixed),"adreno_opp")){
		unsigned long value=strtoul(fixed,&end,10);
		if(!fixed[0]||*end||!value||value>=ARRAY_SIZE(gpu->config.gx)){
			error=EINVAL;goto fail_resources;
		}
		gpu->config.fixed_gx=value;
	}
	if((error=binding.info->backend->platform->resources(gpu)))goto fail_resources;
	if((error=adreno_exec_init(&gpu->exec,&gpu->config)))goto fail_exec;
	gpu->initialized=true;
	if((error=irqs(gpu)))goto fail_irqs;
	__atomic_store_n(&gpu->exec.irq_wake,true,__ATOMIC_RELEASE);
	const adreno_mem*buffers[]={&gpu->config.ring,&gpu->config.memstore};
	for(unsigned i=0;i<ARRAY_SIZE(buffers);i++){
		dma_buffer_view*view=NULL;
		const adreno_mem*memory=buffers[i];
		if((error=dma_buffer_acquire(dev,memory->cpu,memory->iova,memory->size,&view)))goto fail_start;
		dev_dbg(dev,"Adreno %s DMA cpu_coherent=%u uncached=%u IOVA %#"FMT_H64,
			i?"memstore":"ring",memory->cpu_coherent,view->uncached,memory->iova);
		dma_buffer_put(view);
	}
	stage="GMU/CP start and ME_INIT idle";
	if((error=adreno_exec_start(&gpu->exec)))goto fail_start;
	{
		uint32_t fence;
		stage="NOP fence";
		error=adreno_exec_nop(&gpu->exec,&fence);
		if(!error)error=adreno_exec_wait(&gpu->exec,fence,1000U);
		if(!error)stage="pixels",error=adreno_hardware_pixels(gpu);
		if(!error&&gpu->shaders.cpu)stage="paint",error=adreno_hardware_paint(gpu);
		if(!error&&gpu->shaders.cpu)stage="large_paint",error=adreno_hardware_large_paint(gpu,false);
		if(error)goto fail_start;
		gpu->exec.pixel_validated=true;
	}
	if((error=adreno_gfx2d_prepare(&gpu->exec,dev)))goto fail_publish;
	if((error=adreno_hardware_gfx2d_batch(gpu,false)))goto fail_publish;
	gpu->exec.render_validated=true;
	adreno_handoff_setup(gpu);
	if((error=device_handoff_register(&gpu->handoff)))goto fail_handoff;
	if((error=adreno_gfx2d_register(&gpu->exec,dev)))goto fail_publish;
	active_gpu=gpu;
	dev_info(dev,"Adreno %#x GMU and CP started; pixels validated=%u paint validated=%u",
		binding.info->chipid,gpu->exec.pixel_validated,gpu->paint_validated);
	return 0;
	fail_resources:
		if(error!=EPROBE_DEFER)dev_err(dev,"resources: %s",strerror(error));
		goto fail;
	fail_exec: dev_err(dev,"exec init: %s",strerror(error));goto fail;
	fail_irqs: dev_err(dev,"irq setup: %s",strerror(error));goto fail;
	fail_start: dev_err(dev,"exec start (%s): %s",stage,strerror(error));goto fail;
	fail_handoff: dev_err(dev,"handoff registration: %s",strerror(error));goto fail;
	fail_publish: dev_err(dev,"gfx2d registration: %s",strerror(error));goto fail;
fail:
	{
		if(error!=EPROBE_DEFER)
			dev_err(dev,"validation/probe failed: %s; using software rendering",
				strerror(error));
		gpu->exec.pixel_validated=false,gpu->exec.render_validated=false;
		bool started=gpu->initialized;
		int cleanup=gpu_remove(dev);
		if(cleanup){dev->remove_pending=true;return cleanup;}
		adreno_failed_probe_stopped(dev,gmu,error,started);
	}
	return error;
}
static int gmu_probe(device*dev){
	adreno_gmu_host*host=dev?dev->data:NULL;
	if(!host||!dev->res)return EINVAL;
	host->dev=dev;
	return 0;
}
static int gmu_remove(device*dev){
	adreno_gmu_host*host=dev?dev->data:NULL;
	if(!host)return EINVAL;
	if(host->consumer)return EBUSY;
	host->dev=NULL;
	return 0;
}
static const of_match gpu_match[]={
	{"qcom,adreno",NULL},
	{"qcom,adreno-630.1",NULL},{"qcom,adreno-630.2",NULL},
	{"qcom,adreno-690.0",NULL},
	{"qcom,adreno-44050001",NULL},{"qcom,adreno-gpu-gen8-0-1",NULL},
	{"qcom,adreno-44050a01",NULL},{"qcom,adreno-gpu-gen8-2-1",NULL},
	{"qcom,kgsl-3d0",NULL},{NULL,NULL},
};
static const of_match gmu_match[]={
	{"qcom,adreno-gmu",NULL},{"qcom,gmu",NULL},{"qcom,gpu-gmu",NULL},
	{"qcom,adreno-gmu-690.0",NULL},
	{"qcom,adreno-gmu-830.1",NULL},{"qcom,adreno-gmu-840.1",NULL},
	{"qcom,gen7-gmu",NULL},{"qcom,gen8-gmu",NULL},{NULL,NULL},
};
static driver gpu_driver={
	.id="adreno",.name="Qualcomm Adreno GPU",.type=DRIVER_GENERIC,.data_size=sizeof(adreno_platform),
	.of=(of_match*)gpu_match,.probe_check=probe_check,.probe=gpu_probe,.remove=gpu_remove,
	.iommu_sources=adreno_dt_iommu_sources,
	.features={.mmio=true,.translatable=true,.irq=true,.manual_power=true,.private_iommu=true},
};
static driver gmu_driver={
	.id="adreno-gmu",.name="Qualcomm Adreno GMU",.type=DRIVER_GENERIC,.data_size=sizeof(adreno_gmu_host),
	.of=(of_match*)gmu_match,.probe_check=probe_check,.probe=gmu_probe,.remove=gmu_remove,
	.iommu_sources=adreno_dt_gmu_iommu_sources,
	.features={.mmio=true,.translatable=true,.irq=true,.manual_power=true,.private_iommu=true},
};
REGISTER_DRIVER(gpu_driver);
REGISTER_DRIVER(gmu_driver);

static void retry_firmware(void){
	device*dev=device_find_by_driver_id(gpu_driver.id);
	if(dev&&dev->driver==&gpu_driver&&dev->status==DEVICE_DEFERRED)
		(void)driver_call_probe(dev);
}
REGISTER_PROBE_INIT(retry_firmware);

static int hardware_selftest(void){
	adreno_platform*gpu=active_gpu;
	uint32_t fence;
	int error;
	if(!gpu)return ENODEV;
	gpu->exec.pixel_validated=false,gpu->exec.render_validated=false;
	if((error=adreno_gfx2d_unregister(&gpu->exec)))return error;
	error=adreno_exec_nop(&gpu->exec,&fence);
	if(!error)error=adreno_exec_wait(&gpu->exec,fence,1000U);
	if(!error)dev_dbg(gpu->dev,"Adreno NOP fence %u passed",fence);
	if(!error)error=adreno_hardware_pixels(gpu);
	for(unsigned i=0;!error&&i<3U;i++){
		error=adreno_exec_stop(&gpu->exec);
		if(!error)error=adreno_exec_start(&gpu->exec);
		if(!error)error=adreno_exec_nop(&gpu->exec,&fence);
		if(!error)error=adreno_exec_wait(&gpu->exec,fence,1000U);
		if(error)dev_err(gpu->dev,"Adreno stop/start cycle %u: %s",i,strerror(error));
	}
	if(!error&&gpu->shaders.cpu)error=adreno_hardware_paint(gpu);
	if(!error&&gpu->shaders.cpu)error=adreno_hardware_large_paint(gpu,true);
	if(error)dev_err(gpu->dev,"Adreno comparison/cleanup: %s",strerror(error));
	if(!error){
		gpu->exec.pixel_validated=true;
		{
			error=adreno_gfx2d_prepare(&gpu->exec,gpu->dev);
			#if __has_include(<kernel/interaction/display/gfx2d.h>)
			if(!error)error=adreno_hardware_gfx2d_batch(gpu,true);
			#else
			if(!error)error=adreno_hardware_blit2d(gpu);
			#endif
			if(!error){
				gpu->exec.render_validated=true;
				error=adreno_gfx2d_register(&gpu->exec,gpu->dev);
			}
		}
		if(!error)dev_dbg(gpu->dev,"Adreno NOP, pixels and three stop/start cycles passed");
	}
	if(error){
		gpu->exec.pixel_validated=false,gpu->exec.render_validated=false;
		int cleanup=adreno_gfx2d_unregister(&gpu->exec);
		if(!cleanup)cleanup=adreno_exec_abort(&gpu->exec);
		dev_err(gpu->dev,"selftest failed: %s; using software rendering (cleanup %s)",
			strerror(error),strerror(cleanup));
	}
	return error;
}
REGISTER_DRIVER_SELFTEST(adreno_hw,"adreno-hw","Adreno hardware execution",hardware_selftest,
	SELFTEST_ALLOW_ENODEV|SELFTEST_NO_BUS_FLUSH);

static int cp_fault_selftest(void){
	adreno_platform*gpu=active_gpu;
	adreno_mem memory={0};
	if(!gpu||gpu->config.info->backend->paint_isa!=6U||!gpu->config.checkpoints)return ENOTSUP;
	int error=hardware_selftest();
	if(error)return error;
	if((error=adreno_gfx2d_unregister(&gpu->exec)))return error;
	gpu->exec.pixel_validated=false,gpu->exec.render_validated=false;
	if((error=adreno_mem_alloc(gpu->dev,&memory,4096U)))return error;
	uint64_t address=gpu->config.memstore.iova+ADRENO_CHECKPOINT_OFFSET;
	uint32_t*words=memory.cpu;
	const uint32_t commands[]={
		adreno_pkt7(0x3dU,3U),address,address>>32,0xf0010001U,
		adreno_pkt7(0x12U,0U),adreno_pkt7(0x7eU,1U),0U,
		adreno_pkt7(0x3dU,3U),address,address>>32,0xf0010002U,
		adreno_pkt7(0x12U,0U),
	};
	memcpy(words,commands,sizeof(commands));
	error=adreno_exec_indirect_wait(&gpu->exec,&memory,ARRAY_SIZE(commands),1000U);
	uint32_t checkpoint=*(volatile uint32_t*)((uint8_t*)gpu->config.memstore.cpu+ADRENO_CHECKPOINT_OFFSET);
	bool opcode=false;
	for(unsigned i=0;i<gpu->exec.fault_count;i++)
		if(gpu->exec.fault_regs[i].reg==0x823U)opcode=(gpu->exec.fault_regs[i].value&BIT(0))!=0;
	uint32_t sequence;
	if(error==EIO&&opcode&&checkpoint==0xf0010001U&&gpu->exec.state==ADRENO_EXEC_STOPPED&&
		!gpu->exec.power_on&&adreno_exec_nop(&gpu->exec,&sequence)==EIO){
		dev_dbg(gpu->dev,"Adreno CP opcode fault contained; checkpoint %#x STOPPED EIO",checkpoint);
		error=0;
	}else error=EIO;
	if(!gpu->exec.power_on){
		int cleanup=dma_free_coherent_checked(gpu->dev,memory.size,memory.cpu,memory.iova);
		if(!error)error=cleanup;
	}
	return error;
}
REGISTER_DRIVER_SELFTEST(adreno_cp_fault,"adreno-cp-fault","Adreno CP opcode fault containment",
	cp_fault_selftest,SELFTEST_EXPLICIT|SELFTEST_NO_BUS_FLUSH);
