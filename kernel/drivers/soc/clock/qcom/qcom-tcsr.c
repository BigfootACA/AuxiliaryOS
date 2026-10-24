/* SPDX-License-Identifier: (GPL-2.0-only OR BSD-2-Clause) */
/* Qualcomm SM8750 TCSR clock controller, adapted from Linux mainline. */

#define TAG "qcom-tcsr-clock"
#include<defines.h>
#include<assert.h>
#include<errno.h>
#include<stdint.h>
#include<stddef.h>
#include<stdbool.h>
#include<string.h>
#include<list.h>
#include<libfdt.h>
#include<kernel/core/fdt.h>
#include<kernel/core/of.h>
#include<kernel/core/log.h>
#include<kernel/core/spinlock.h>
#include<kernel/task/task.h>
#include<kernel/task/sync.h>
#include<kernel/core/sections.h>
#include<kernel/core/initdata.h>
#include<kernel/core/driver.h>
#include<kernel/soc/clock.h>
#include<kernel/core/regmap.h>

#define TCSR_CLOCKS      4U
#define TCSR_PCIE0       0U
#define TCSR_UFS         1U
#define TCSR_USB2        2U
#define TCSR_USB3        3U
#define TCSR_LAST_REG    0x3000U
#define TCSR_ENABLE_MASK BIT(0)

typedef struct qcom_tcsr qcom_tcsr;
typedef struct qcom_tcsr_clock{
	qcom_tcsr*owner;
	clk_hw hw;
	uint32_t offset;
}qcom_tcsr_clock;

struct qcom_tcsr{
	device*dev;
	regmap*map;
	qcom_tcsr_clock clocks[TCSR_CLOCKS];
	clk_hw*clock_hws[TCSR_CLOCKS];
	clk_provider provider;
	unsigned registered_clocks;
};

static const char*const qcom_tcsr_names[TCSR_CLOCKS]={
	[TCSR_PCIE0]="tcsr_pcie_0_clkref_en",
	[TCSR_UFS]="tcsr_ufs_clkref_en",
	[TCSR_USB2]="tcsr_usb2_clkref_en",
	[TCSR_USB3]="tcsr_usb3_clkref_en",
};

static qcom_tcsr_clock*qcom_tcsr_from_hw(clk_hw*hw){
	return hw?hw->private:NULL;
}

static int qcom_tcsr_enable(clk_hw*hw){
	qcom_tcsr_clock*clock=qcom_tcsr_from_hw(hw);
	if(clock&&clock->owner&&clock->owner->map)
		return regmap_set_bits(clock->owner->map,clock->offset,TCSR_ENABLE_MASK);
	return EINVAL;
}

static void qcom_tcsr_disable(clk_hw*hw){
	qcom_tcsr_clock*clock=qcom_tcsr_from_hw(hw);
	if(clock&&clock->owner&&clock->owner->map)
		(void)regmap_clear_bits(clock->owner->map,clock->offset,TCSR_ENABLE_MASK);
}

static int qcom_tcsr_is_enabled(clk_hw*hw){
	qcom_tcsr_clock*clock=qcom_tcsr_from_hw(hw);
	uint32_t value;
	int r;
	if(unlikely(!clock||!clock->owner||!clock->owner->map))return EINVAL;
	if((r=regmap_read(clock->owner->map,clock->offset,&value))!=0)return r;
	return !!(value&TCSR_ENABLE_MASK);
}

static uint64_t qcom_tcsr_rate(clk_hw*hw,uint64_t parent_rate){
	(void)hw;
	return parent_rate;
}

static const clk_ops qcom_tcsr_ops={
	.enable=qcom_tcsr_enable,
	.disable=qcom_tcsr_disable,
	.is_enabled=qcom_tcsr_is_enabled,
	.recalc_rate=qcom_tcsr_rate,
};

static int qcom_tcsr_unregister_clocks(qcom_tcsr*tcsr){
	bool provider_removed=false;
	int r,restore;
	if(!tcsr)return EINVAL;
	if(tcsr->provider.registered){
		if((r=clk_provider_unregister(&tcsr->provider))!=0)return r;
		provider_removed=true;
	}
	if(
		tcsr->registered_clocks&&
		(r=clk_hw_bulk_unregister(
			tcsr->clock_hws,
			tcsr->registered_clocks
		))!=0
	){
		if(provider_removed&&(restore=clk_provider_register(&tcsr->provider))!=0)return restore;
		return r;
	}
	tcsr->registered_clocks=0;
	return 0;
}

static int qcom_tcsr_probe(device*dev){
	qcom_tcsr*tcsr;
	device_mem*resource;
	regmap_config config={
		.reg_bits=32,
		.val_bits=32,
		.reg_stride=4,
		.max_register=TCSR_LAST_REG,
		.fast_io=true,
	};
	clk*parent=NULL;
	clk_hw*parent_hw;
	int r;
	if(
		unlikely(
			!dev||!(tcsr=dev->data)||(resource=dev->res)==NULL||
			resource->next||resource->length<TCSR_LAST_REG+sizeof(uint32_t)||
			resource->length>SIZE_MAX
		)
	)return ENODEV;
	tcsr->dev=dev;
	tcsr->map=regmap_init_mmio(
		dev,
		(void*)(uintptr_t)resource->base,
		(size_t)resource->length,
		&config
	);
	if(!tcsr->map){
		int error=errno;
		return error?error:ENOMEM;
	}
	/* The downstream binding names no input; its driver takes the XO by name. */
	if(!fdt_getprop(of_node_get_fdt(&dev->of),dev->of.node,"clocks",NULL)){
		if(!(parent_hw=clk_hw_get_by_name("bi_tcxo"))){
			r=EPROBE_DEFER;
			goto fail_map;
		}
	}else if(!(parent=clk_get_index(dev,0))){
		r=errno?:EPROBE_DEFER;
		goto fail_map;
	}else parent_hw=parent->hw;
	for(unsigned i=0;i<TCSR_CLOCKS;i++){
		qcom_tcsr_clock*clock=&tcsr->clocks[i];
		clock->owner=tcsr;
		clock->offset=i*0x1000U;
		clock->hw=(clk_hw){
			.name=qcom_tcsr_names[i],
			.ops=&qcom_tcsr_ops,
			.private=clock,
		};
		if(i!=TCSR_PCIE0){
			clock->hw.parent_storage=parent_hw;
			clock->hw.parents=&clock->hw.parent_storage;
			clock->hw.num_parents=1;
		}
		tcsr->clock_hws[i]=&clock->hw;
		if((r=clk_hw_register(&clock->hw))!=0)goto fail_clocks;
		tcsr->registered_clocks++;
	}
	if(parent)clk_put(parent);
	parent=NULL;
	tcsr->provider=(clk_provider){
		.dev=dev,
		.clocks=tcsr->clock_hws,
		.num_clocks=TCSR_CLOCKS,
		.clock_cells=1,
		.xlate=clk_provider_simple_xlate,
	};
	if((r=clk_provider_register(&tcsr->provider))!=0)goto fail_clocks;
	dev_info(dev,"Qualcomm SM8750 TCSR clock controller");
	return 0;
fail_clocks:
	if(parent)clk_put(parent);
	(void)qcom_tcsr_unregister_clocks(tcsr);
fail_map:
	(void)regmap_exit(tcsr->map);
	tcsr->map=NULL;
	return r;
}

static int qcom_tcsr_remove(device*dev){
	qcom_tcsr*tcsr=dev?dev->data:NULL;
	int r;
	if(unlikely(!tcsr))return EINVAL;
	if((r=qcom_tcsr_unregister_clocks(tcsr))!=0)return r;
	if(tcsr->map&&(r=regmap_exit(tcsr->map))!=0)return r;
	tcsr->map=NULL;
	tcsr->dev=NULL;
	return 0;
}

static of_match qcom_tcsr_matches[]={
	{"qcom,sm8750-tcsr",NULL},
	{"qcom,sun-tcsrcc",NULL},
	{NULL,NULL},
};

static driver qcom_tcsr_driver={
	.id="qcom-tcsr-clock",
	.name="Qualcomm TCSR clock controller",
	.type=DRIVER_CLOCK,
	.data_size=sizeof(qcom_tcsr),
	.probe=qcom_tcsr_probe,
	.remove=qcom_tcsr_remove,
	.of=qcom_tcsr_matches,
	.features={
		.mmio=true,
		.translatable=true,
	},
};

REGISTER_DRIVER(qcom_tcsr_driver);
