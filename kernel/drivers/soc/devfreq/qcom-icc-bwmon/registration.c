/* SPDX-License-Identifier: LGPL-3.0-or-later */

#define TAG "qcom-icc-bwmon"
#include"bwmon.h"

static int bwmon_validate_resources(qcom_bwmon*bwmon){
	const qcom_bwmon_layout*layout=bwmon->data->layout;
	device_mem*monitor=bwmon->dev->res;
	device_mem*global=monitor?monitor->next:NULL;
	uint64_t monitor_required=(uint64_t)layout->zone_max+
		BWMON_ZONE_COUNT*sizeof(uint32_t);
	uint64_t global_required=(uint64_t)bwmon->data->global_irq_enable+
		sizeof(uint32_t);
	if(!monitor||!monitor->base||monitor->length<monitor_required||monitor->length>SIZE_MAX)return ERANGE;
	if(bwmon->data->separate_global){
		if(!global||!global->base||global->length<global_required||global->length>SIZE_MAX||global->next)return ERANGE;
	}else if(global)return EINVAL;
	bwmon->base=(uint8_t*)(uintptr_t)monitor->base;
	bwmon->size=(size_t)monitor->length;
	if(global){
		bwmon->global_base=(uint8_t*)(uintptr_t)global->base;
		bwmon->global_size=(size_t)global->length;
	}
	return 0;
}

static int qcom_bwmon_probe(device*dev){
	qcom_bwmon*bwmon;
	uint64_t threshold;
	uint32_t minimum;
	int r;
	if(unlikely(!dev||!(bwmon=dev->data)||!dev->of.match))return ENODEV;
	bwmon->data=dev->of.match->data;
	if(unlikely(!bwmon->data))return ENODEV;
	bwmon->dev=dev;
	spinlock_init(&bwmon->state_lock);
	if((r=bwmon_validate_resources(bwmon))!=0)return r;

	/* Quiesce inherited firmware state before installing the handler. */
	bwmon_stop(bwmon);
	/*
	 * A vendor tree's monitor has no operating points. Nothing here uses
	 * it then, and it stays stopped for the next system.
	 */
	r=bwmon_parse_min_bw(bwmon,&minimum);
	if(r==ENOENT){
		dev_debug(dev,"no operating points; monitor left stopped");
		return 0;
	}
	if(r!=0)return r;
	threshold=((uint64_t)(minimum/bwmon->data->count_unit_kb)*
		bwmon->data->sample_ms)/BWMON_MSEC_PER_SEC;
	if(threshold>BWMON_THRESHOLD_MASK)return ERANGE;
	bwmon->threshold=(uint32_t)threshold;

	if((r=of_irq_get(&dev->of,0,&bwmon->irq,&bwmon->irq_type))!=0)return r;
	if((r=irq_register(bwmon->irq,bwmon_irq,bwmon,"qcom-icc-bwmon"))!=0)
		return r;
	bwmon->irq_registered=true;
	if(bwmon->irq_type!=IRQ_TYPE_NONE&&(r=irq_set_type(bwmon->irq,bwmon->irq_type))!=0)goto fail;

	bwmon->desc.name=dev->id;
	bwmon->desc.driver_data=bwmon;
	bwmon->desc.ops=&bwmon_event_ops;
	if((r=devfreq_event_register(&bwmon->event,dev,&bwmon->desc))!=0)
		goto fail;
	bwmon->event_registered=true;
	irq_enable(bwmon->irq);
	dev_info(dev,"Qualcomm ICC bandwidth monitor registered (%u KiB unit)",bwmon->data->count_unit_kb);
	return 0;
fail:
	bwmon_stop(bwmon);
	if(bwmon->irq_registered){
		int cleanup=irq_unregister_handler(bwmon->irq,bwmon_irq,bwmon);
		if(cleanup&&cleanup!=ENOENT){
			dev->remove_pending=true;
			return cleanup;
		}
		bwmon->irq_registered=false;
	}
	return r;
}

static int qcom_bwmon_remove(device*dev){
	qcom_bwmon*bwmon;
	uintn_t flags;
	int r;
	if(unlikely(!dev||!(bwmon=dev->data)))return EINVAL;
	if(bwmon->event_registered){
		if((r=devfreq_event_unregister(&bwmon->event))!=0)return r;
		bwmon->event_registered=false;
	}
	flags=spinlock_lock_irqsave(&bwmon->state_lock);
	bwmon->stopping=true,bwmon->enabled=false;
	bwmon_stop(bwmon);
	spinlock_unlock_irqrestore(&bwmon->state_lock,flags);
	if(bwmon->irq_registered){
		r=irq_unregister_handler(bwmon->irq,bwmon_irq,bwmon);
		if(r&&r!=ENOENT)return r;
		bwmon->irq_registered=false;
	}
	return 0;
}

static of_match qcom_bwmon_of_match[]={
	{"qcom,msm8998-bwmon",&msm8998_bwmon_data},
	{"qcom,sdm845-bwmon",&sdm845_cpu_bwmon_data},
	{"qcom,sdm845-llcc-bwmon",&sdm845_llcc_bwmon_data},
	{"qcom,sc7280-llcc-bwmon",&sc7280_llcc_bwmon_data},
	{"qcom,sc7280-cpu-bwmon",&sdm845_cpu_bwmon_data},
	{"qcom,sc8280xp-cpu-bwmon",&sdm845_cpu_bwmon_data},
	{"qcom,sm8550-cpu-bwmon",&sdm845_cpu_bwmon_data},
	/* Vendor trees: a v4 monitor with its global registers apart. */
	{"qcom,bwmon4",&msm8998_bwmon_data},
	{NULL,NULL},
};

static driver qcom_bwmon_driver={
	.id="qcom-icc-bwmon",
	.name="Qualcomm interconnect bandwidth monitor",
	.type=DRIVER_GENERIC,
	.data_size=sizeof(qcom_bwmon),
	.probe=qcom_bwmon_probe,
	.remove=qcom_bwmon_remove,
	.of=qcom_bwmon_of_match,
	.features={
		.mmio=true,
		.translatable=true,
		.irq=true,
	},
};

REGISTER_DRIVER(qcom_bwmon_driver);
