/*
 * Copyright (C) 2026 BigfootACA <bigfoot@classfun.cn>
 * SPDX-License-Identifier: LGPL-3.0-or-later
 * Qualcomm QUPv3 GENI wrapper lifecycle and bus translation.
 */

#define TAG "qcom-geni-se"
#include<defines.h>
#include<assert.h>
#include<errno.h>
#include<limits.h>
#include<stdint.h>
#include<stddef.h>
#include<string.h>
#include<libfdt.h>
#include<kernel/core/log.h>
#include<kernel/core/of.h>
#include<kernel/mm/mmio.h>
#include<kernel/core/sections.h>
#include<kernel/core/initdata.h>
#include<kernel/core/driver.h>
#include<kernel/bus/bus.h>
#include<kernel/soc/clock.h>
#include<kernel/soc/iommu.h>
#include<kernel/soc/dma.h>
#include<kernel/soc/qcom/geni-se.h>

typedef struct geni_wrapper_desc{
	const char*clock_names[GENI_MAX_WRAPPER_CLOCKS];
	unsigned num_clocks;
}geni_wrapper_desc;

int geni_se_find_wrapper(device*dev,geni_wrapper**wrapper){
	of_phandle_args args;
	device*wrapper_dev=NULL;
	fdt tree;
	int r;
	if(wrapper)*wrapper=NULL;
	if(!dev||!wrapper)return EINVAL;
	if(dev->parent&&dev->parent->driver&&strcmp(dev->parent->driver->id,"qcom-geni-se")==0)
		wrapper_dev=dev->parent;
	else{
		r=of_parse_phandle_with_fixed_args(&dev->of,"qcom,wrapper-core",0,0,&args);
		if(!r)tree=of_node_get_fdt(&args.node);
		else if(r!=ENOENT)return r;
		else{
			tree=of_node_get_fdt(&dev->of);
			if(tree)args.node.node=fdt_parent_offset(tree,dev->of.node);
		}
		if(!tree||args.node.node<0)return ENODEV;
		wrapper_dev=device_find_by_node(tree,args.node.node);
	}
	if(!wrapper_dev||!wrapper_dev->driver||strcmp(wrapper_dev->driver->id,"qcom-geni-se")!=0)return ENODEV;
	if(!wrapper_dev->data||(wrapper_dev->status!=DEVICE_STARTED&&
		!(wrapper_dev->status==DEVICE_PROBING&&dev->parent==wrapper_dev)))return EPROBE_DEFER;
	*wrapper=wrapper_dev->data;
	return 0;
}

clk*geni_se_get_clock(device*dev){
	fdt tree;
	if(!dev||(tree=of_node_get_fdt(&dev->of))==NULL)EPRET(EINVAL);
	if(fdt_stringlist_search(tree,dev->of.node,"clock-names","se")>=0)
		return clk_get(dev,"se");
	if(fdt_stringlist_search(tree,dev->of.node,"clock-names","se-clk")>=0)
		return clk_get(dev,"se-clk");
	EPRET(ENOENT);
}

static const geni_wrapper_desc qup_desc={
	.clock_names={"m-ahb","s-ahb"},
	.num_clocks=2,
};
static const geni_wrapper_desc downstream_qup_desc={.num_clocks=0};
static const geni_wrapper_desc i2c_hub_desc={
	.clock_names={"s-ahb"},
	.num_clocks=1,
};
static const geni_wrapper_desc sa8255p_desc={.num_clocks=0};

static int geni_wrapper_attach_dma(device*dev){
	fdt tree=of_node_get_fdt(&dev->of);
	int found=-1;
	if(!tree||fdt_getprop(tree,dev->of.node,"iommus",NULL))return 0;
	for(int node=fdt_first_subnode(tree,dev->of.node);node>=0;node=fdt_next_subnode(tree,node)){
		of_node binding={.fdt=&tree,.node=node};
		if(!of_is_compatible(&binding,"qcom,qupv3-geni-se-cb")||!of_is_enabled(&binding))continue;
		if(found>=0)return EINVAL;
		found=node;
	}
	if(found<0)return 0;
	of_node binding={.fdt=&tree,.node=found};
	if(!fdt_getprop(tree,found,"iommus",NULL))return EINVAL;
	return iommu_attach_device_from_node(dev,&binding);
}

static void geni_wrapper_release(geni_wrapper*wrapper){
	if(!wrapper)return;
	for(unsigned i=0;i<wrapper->num_clocks;i++)if(wrapper->clocks[i]){
		clk_put(wrapper->clocks[i]);
		wrapper->clocks[i]=NULL;
	}
	wrapper->num_clocks=0;
	wrapper->dev=NULL;
	wrapper->base=NULL;
}

static int geni_wrapper_probe(device*dev){
	const geni_wrapper_desc*desc;
	geni_wrapper*wrapper;
	int r=0;
	if(
		!dev||!(wrapper=dev->data)||!dev->of.match||!(desc=dev->of.match->data)||
		!dev->res||dev->res->next||dev->res->length<QUPV3_HW_VER_REG+4U
	)return ENODEV;
	memzero(wrapper,sizeof(*wrapper));
	wrapper->dev=dev;
	wrapper->base=(uint8_t*)(uintptr_t)dev->res->base;
	if((r=geni_wrapper_attach_dma(dev))!=0)goto fail;
	for(unsigned i=0;i<desc->num_clocks;i++){
		if(!(wrapper->clocks[i]=clk_get(dev,desc->clock_names[i]))){
			r=errno?:EPROBE_DEFER;
			goto fail;
		}
		wrapper->num_clocks++;
	}
	/*
	 * Wrapper registers need the QUP core clock, which only an active serial
	 * engine holds; a previous kernel may have released it, so as in Linux
	 * the wrapper probe does not touch the hardware.
	 */
	dev_info(dev,"QUPv3 GENI wrapper at 0x%"FMT_H64,dev->res->real);
	return 0;
	fail:
	geni_wrapper_release(wrapper);
	return r;
}

static int geni_wrapper_remove(device*dev){
	geni_wrapper*wrapper;
	if(!dev||!(wrapper=dev->data))return EINVAL;
	if(dma_device_has_mappings(dev))return EBUSY;
	geni_wrapper_release(wrapper);
	return 0;
}

static int geni_wrapper_translate(device*dev,uint64_t input,uint64_t*output){
	if(unlikely(!dev||!output))return EINVAL;
	*output=input;
	return 0;
}

static const of_match geni_wrapper_of_match[]={
	{"qcom,geni-se-qup",&qup_desc},
	{"qcom,qupv3-geni-se",&downstream_qup_desc},
	{"qcom,geni-se-i2c-master-hub",&i2c_hub_desc},
	{"qcom,sa8255p-geni-se-qup",&sa8255p_desc},
	{NULL,NULL},
};

static bus_driver geni_wrapper_driver={
	.driver={
		.id="qcom-geni-se",
		.name="Qualcomm QUPv3 GENI wrapper",
		.type=DRIVER_BUS,
		.data_size=sizeof(geni_wrapper),
		.probe=geni_wrapper_probe,
		.remove=geni_wrapper_remove,
		.of=(of_match*)geni_wrapper_of_match,
		.features={
			.mmio=true,
			.translatable=true,
			.bus_translate=true,
		},
	},
	.translate=geni_wrapper_translate,
};

REGISTER_DRIVER(geni_wrapper_driver);
