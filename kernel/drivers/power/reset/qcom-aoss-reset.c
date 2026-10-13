/* SPDX-License-Identifier: LGPL-3.0-or-later */
/* Qualcomm AOSS reset controller, based on Linux reset-qcom-aoss.c. */

#define TAG "qcom-aoss-reset"
#include<defines.h>
#include<assert.h>
#include<errno.h>
#include<stdint.h>
#include<stddef.h>
#include<stdbool.h>
#include<list.h>
#include<libfdt.h>
#include<kernel/core/fdt.h>
#include<kernel/core/of.h>
#include<kernel/mm/mmio.h>
#include<kernel/core/log.h>
#include<kernel/core/kernel.h>
#include<kernel/task/task.h>
#include<kernel/core/sections.h>
#include<kernel/core/initdata.h>
#include<kernel/core/driver.h>
#include<kernel/soc/reset.h>

typedef struct qcom_aoss_reset{
	device*dev;
	uint8_t*base;
	reset_controller controller;
}qcom_aoss_reset;

static const uint32_t qcom_aoss_offsets[]={
	0x10000U,0x11000U,0x12000U,0x13000U,
	0x14000U,0x20000U,0x30000U,
};

static int qcom_aoss_set(reset_controller*controller,uint32_t id,bool asserted){
	qcom_aoss_reset*reset=controller?controller->private:NULL;
	if(unlikely(!reset||id>=ARRAY_SIZE(qcom_aoss_offsets)))return EINVAL;
	mmio_write32(reset->base+qcom_aoss_offsets[id],asserted?1U:0U);
	/* Six 32 kHz sleep-clock cycles are required after either edge. */
	usleep(200);
	return 0;
}

static int qcom_aoss_assert(reset_controller*controller,uint32_t id){
	return qcom_aoss_set(controller,id,true);
}

static int qcom_aoss_deassert(reset_controller*controller,uint32_t id){
	return qcom_aoss_set(controller,id,false);
}

static int qcom_aoss_status(reset_controller*controller,uint32_t id){
	qcom_aoss_reset*reset=controller?controller->private:NULL;
	if(unlikely(!reset||id>=ARRAY_SIZE(qcom_aoss_offsets)))return EINVAL;
	return !!(mmio_read32(reset->base+qcom_aoss_offsets[id])&1U);
}

static int qcom_aoss_pulse(reset_controller*controller,uint32_t id){
	int r;
	if((r=qcom_aoss_assert(controller,id))!=0)return r;
	return qcom_aoss_deassert(controller,id);
}

static const reset_controller_ops qcom_aoss_ops={
	.assert_reset=qcom_aoss_assert,
	.deassert_reset=qcom_aoss_deassert,
	.status=qcom_aoss_status,
	.reset=qcom_aoss_pulse,
};

static int qcom_aoss_probe(device*dev){
	qcom_aoss_reset*reset;
	if(unlikely(!dev||!(reset=dev->data)||!dev->res))return EINVAL;
	if(dev->res->length<qcom_aoss_offsets[ARRAY_SIZE(qcom_aoss_offsets)-1U]+4U)
		return ERANGE;
	reset->dev=dev;
	reset->base=(uint8_t*)(uintptr_t)dev->res->base;
	reset->controller=(reset_controller){
		.dev=dev,
		.of_fdt=of_node_get_fdt(&dev->of),
		.of_node=dev->of.node,
		.ops=&qcom_aoss_ops,
		.count=ARRAY_SIZE(qcom_aoss_offsets),
		.private=reset,
		.of_node_valid=true,
	};
	return reset_controller_register(&reset->controller);
}

static of_match qcom_aoss_matches[]={
	{"qcom,sdm845-aoss-cc",NULL},
	{NULL,NULL},
};

static driver qcom_aoss_reset_driver={
	.id="qcom-aoss-reset",
	.name="Qualcomm AOSS reset controller",
	.type=DRIVER_GENERIC,
	.data_size=sizeof(qcom_aoss_reset),
	.probe=qcom_aoss_probe,
	.of=qcom_aoss_matches,
	.features={
		.mmio=true,
		.translatable=true,
	},
};

REGISTER_DRIVER(qcom_aoss_reset_driver);
