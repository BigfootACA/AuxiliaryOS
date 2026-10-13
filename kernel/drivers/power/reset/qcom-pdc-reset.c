/* SPDX-License-Identifier: LGPL-3.0-or-later */
/* Qualcomm PDC global reset controller, based on Linux reset-qcom-pdc.c. */

#define TAG "qcom-pdc-reset"
#include<defines.h>
#include<assert.h>
#include<errno.h>
#include<stdint.h>
#include<stddef.h>
#include<stdbool.h>
#include<libfdt.h>
#include<kernel/core/fdt.h>
#include<kernel/core/of.h>
#include<kernel/mm/mmio.h>
#include<kernel/core/log.h>
#include<kernel/core/spinlock.h>
#include<kernel/core/sections.h>
#include<kernel/core/initdata.h>
#include<kernel/core/driver.h>
#include<kernel/soc/reset.h>

typedef struct qcom_pdc_desc{
	uint32_t offset;
	uint32_t count;
}qcom_pdc_desc;

typedef struct qcom_pdc_reset{
	device*dev;
	uint8_t*base;
	const qcom_pdc_desc*desc;
	spinlock lock;
	reset_controller controller;
}qcom_pdc_reset;

static const qcom_pdc_desc sdm845_pdc_desc={.offset=0x100U,.count=10U};
static const qcom_pdc_desc sc7280_pdc_desc={.offset=0x1000U,.count=12U};

static int qcom_pdc_set(reset_controller*controller,uint32_t id,bool asserted){
	qcom_pdc_reset*reset=controller?controller->private:NULL;
	uint32_t value,mask;
	uintn_t flags;
	if(unlikely(!reset||!reset->desc||id>=reset->desc->count))return EINVAL;
	mask=(uint32_t)BIT(id);
	flags=spinlock_lock_irqsave(&reset->lock);
	value=mmio_read32(reset->base+reset->desc->offset);
	if(asserted)value|=mask;
	else value&=~mask;
	mmio_write32(reset->base+reset->desc->offset,value);
	(void)mmio_read32(reset->base+reset->desc->offset);
	spinlock_unlock_irqrestore(&reset->lock,flags);
	return 0;
}

static int qcom_pdc_assert(reset_controller*controller,uint32_t id){
	return qcom_pdc_set(controller,id,true);
}

static int qcom_pdc_deassert(reset_controller*controller,uint32_t id){
	return qcom_pdc_set(controller,id,false);
}

static int qcom_pdc_status(reset_controller*controller,uint32_t id){
	qcom_pdc_reset*reset=controller?controller->private:NULL;
	if(unlikely(!reset||!reset->desc||id>=reset->desc->count))return EINVAL;
	return !!(mmio_read32(reset->base+reset->desc->offset)&BIT(id));
}

static const reset_controller_ops qcom_pdc_ops={
	.assert_reset=qcom_pdc_assert,
	.deassert_reset=qcom_pdc_deassert,
	.status=qcom_pdc_status,
};

static int qcom_pdc_probe(device*dev){
	qcom_pdc_reset*reset;
	if(unlikely(!dev||!(reset=dev->data)||!dev->res||!dev->of.match))return EINVAL;
	reset->desc=dev->of.match->data;
	if(unlikely(!reset->desc))return EINVAL;
	if(dev->res->length<reset->desc->offset+4U)return ERANGE;
	reset->dev=dev;
	reset->base=(uint8_t*)(uintptr_t)dev->res->base;
	spinlock_init(&reset->lock);
	reset->controller=(reset_controller){
		.dev=dev,
		.of_fdt=of_node_get_fdt(&dev->of),
		.of_node=dev->of.node,
		.ops=&qcom_pdc_ops,
		.count=reset->desc->count,
		.private=reset,
		.of_node_valid=true,
	};
	return reset_controller_register(&reset->controller);
}

static of_match qcom_pdc_matches[]={
	{"qcom,sc7280-pdc-global",&sc7280_pdc_desc},
	{"qcom,sdm845-pdc-global",&sdm845_pdc_desc},
	{NULL,NULL},
};

static driver qcom_pdc_reset_driver={
	.id="qcom-pdc-reset",
	.name="Qualcomm PDC global reset controller",
	.type=DRIVER_GENERIC,
	.data_size=sizeof(qcom_pdc_reset),
	.probe=qcom_pdc_probe,
	.of=qcom_pdc_matches,
	.features={
		.mmio=true,
		.translatable=true,
	},
};

REGISTER_DRIVER(qcom_pdc_reset_driver);
