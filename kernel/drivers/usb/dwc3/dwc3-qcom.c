/*
 * Copyright (C) 2023-2026 BigfootACA <bigfoot@classfun.cn>
 * SPDX-License-Identifier: LGPL-3.0-or-later
 * Qualcomm legacy DWC3 wrapper power, clock and reset glue
 */

#define TAG "dwc3-qcom"
#ifdef ACPI_DT_HOST
#include<kernel/firmware/acpi-dt.h>
#else
#include<defines.h>
#include<assert.h>
#include<errno.h>
#include<limits.h>
#include<stdint.h>
#include<stddef.h>
#include<stdbool.h>
#include<stdlib.h>
#include<string.h>
#include<libfdt.h>
#include<kernel/core/kernel.h>
#include<kernel/core/log.h>
#include<kernel/mm/mmio.h>
#include<kernel/core/fdt.h>
#include<kernel/core/of.h>
#include<kernel/soc/interconnect.h>
#include<kernel/core/sections.h>
#include<kernel/core/initdata.h>
#include<kernel/core/driver.h>
#include<kernel/power/regulator.h>
#include<platform.h>
#include"../host/hcd-platform.h"
#include"dwc3-qcom.h"

#define QSCRATCH_GENERAL_CFG 0x08
#define QSCRATCH_HS_PHY_CTRL 0x10
#define QSCRATCH_SS_PHY_CTRL 0x30
#define PIPE_UTMI_CLK_SEL    BIT(0)
#define PIPE3_PHYSTATUS_SW   BIT(3)
#define PIPE_UTMI_CLK_DIS    BIT(8)
#define UTMI_OTG_VBUS_VALID  BIT(20)
#define LANE0_PWR_PRESENT    BIT(24)
#define SW_SESSVLD_SEL       BIT(28)
#define QSCRATCH_BASE_OFFSET 0xf8800
#define QSCRATCH_SIZE        0x400

#define USB_MEMORY_AVG_HS_BW  240000U
#define USB_MEMORY_PEAK_HS_BW 700000U
#define USB_MEMORY_AVG_SS_BW  1000000U
#define USB_MEMORY_PEAK_SS_BW 2500000U
#define APPS_USB_PEAK_BW      40000U

typedef struct qcom_dwc3_wrapper{
	usb_hcd_resources resources;
	qcom_dwc3_interconnect interconnect;
	regulator*gdsc;
	uint8_t*base;
	uint8_t*qscratch;
	size_t length;
	bool gdsc_enabled;
	bool vbus_override;
	bool vbus_override_valid;
}qcom_dwc3_wrapper;

static const char*qcom_dwc3_maximum_speed(device*dev){
	fdt tree;
	const char*speed;
	int child,length;
	if(!dev||(tree=of_node_get_fdt(&dev->of))==NULL)return NULL;
	speed=fdt_getprop(tree,dev->of.node,"maximum-speed",&length);
	if(speed&&length>0&&strnlen(speed,(size_t)length)<(size_t)length)return speed;
	fdt_for_each_subnode(child,tree,dev->of.node){
		if(fdt_node_check_compatible(tree,child,"snps,dwc3")!=0&&fdt_node_check_compatible(tree,child,"synopsys,dwc3")!=0)continue;
		speed=fdt_getprop(tree,child,"maximum-speed",&length);
		if(speed&&length>0&&strnlen(speed,(size_t)length)<(size_t)length)
			return speed;
	}
	return NULL;
}

static bool qcom_dwc3_high_speed_only(device*dev){
	const char*speed=qcom_dwc3_maximum_speed(dev);
	return speed&&(!strcmp(speed,"low-speed")||!strcmp(speed,"full-speed")||
		!strcmp(speed,"high-speed")||!strcmp(speed,"wireless"));
}

void qcom_dwc3_interconnect_release(qcom_dwc3_interconnect*interconnect){
	if(!interconnect)return;
	icc_put(interconnect->apps);
	interconnect->apps=NULL;
	icc_put(interconnect->ddr);
	interconnect->ddr=NULL;
}

int qcom_dwc3_interconnect_prepare(device*dev,qcom_dwc3_interconnect*interconnect){
	fdt tree;
	uint32_t average,peak;
	int r;
	if(unlikely(!dev||!interconnect||(tree=of_node_get_fdt(&dev->of))==NULL))RET(EINVAL);
	if(!fdt_getprop(tree,dev->of.node,"interconnects",NULL))return 0;
	interconnect->ddr=icc_get(dev,"usb-ddr");
	if(!interconnect->ddr)return errno?:ENODEV;
	interconnect->apps=icc_get(dev,"apps-usb");
	if(!interconnect->apps&&errno==ENOENT)interconnect->apps=icc_get(dev,"ddr-usb");
	if(!interconnect->apps){
		r=errno?:ENODEV;
		goto fail;
	}
	if(qcom_dwc3_high_speed_only(dev)){
		average=USB_MEMORY_AVG_HS_BW;
		peak=USB_MEMORY_PEAK_HS_BW;
	}else{
		average=USB_MEMORY_AVG_SS_BW;
		peak=USB_MEMORY_PEAK_SS_BW;
	}
	if((r=icc_set_bw(interconnect->ddr,average,peak))!=0)goto fail;
	if((r=icc_set_bw(interconnect->apps,0,APPS_USB_PEAK_BW))!=0)goto fail;
	return 0;
fail:
	qcom_dwc3_interconnect_release(interconnect);
	return r;
}

static bool qcom_dwc3_of_bool(device*dev,const char*name){
	fdt tree=of_node_get_fdt(&dev->of);
	int length;
	return tree&&fdt_getprop(tree,dev->of.node,name,&length)!=NULL;
}

static int qcom_dwc3_update_bits(uint8_t*base,uint32_t offset,uint32_t set,uint32_t clear){
	uint32_t mask=set|clear;
	uint32_t value=mmio_read32(base+offset);
	value=(value&~clear)|set;
	mmio_write32(base+offset,value);
	if((mmio_read32(base+offset)&mask)!=(set&mask))return EIO;
	return 0;
}

static int qcom_dwc3_select_utmi_clk(uint8_t*base){
	int r;
	if((r=qcom_dwc3_update_bits(base,QSCRATCH_GENERAL_CFG,PIPE_UTMI_CLK_DIS,0))!=0)return r;
	usleep(100);
	if((r=qcom_dwc3_update_bits(base,QSCRATCH_GENERAL_CFG,PIPE_UTMI_CLK_SEL|PIPE3_PHYSTATUS_SW,0))!=0)return r;
	usleep(100);
	return qcom_dwc3_update_bits(base,QSCRATCH_GENERAL_CFG,0,PIPE_UTMI_CLK_DIS);
}

static int qcom_dwc3_set_vbus_override(qcom_dwc3_wrapper*wrapper,bool enabled){
	uint32_t hs_mask=UTMI_OTG_VBUS_VALID|SW_SESSVLD_SEL;
	uint32_t ss_mask=LANE0_PWR_PRESENT;
	uint32_t hs_set=enabled?UTMI_OTG_VBUS_VALID|SW_SESSVLD_SEL:0;
	uint32_t hs_clear=enabled?0:UTMI_OTG_VBUS_VALID|SW_SESSVLD_SEL;
	uint32_t ss_set=enabled?LANE0_PWR_PRESENT:0;
	uint32_t ss_clear=enabled?0:LANE0_PWR_PRESENT;
	uint32_t hs_old,ss_old;
	int original,rollback_hs,rollback_ss,r;
	if(unlikely(!wrapper||!wrapper->qscratch||wrapper->length<QSCRATCH_SIZE))return EINVAL;
	if(wrapper->vbus_override_valid&&wrapper->vbus_override==enabled)return 0;
	hs_old=mmio_read32(wrapper->qscratch+QSCRATCH_HS_PHY_CTRL);
	ss_old=mmio_read32(wrapper->qscratch+QSCRATCH_SS_PHY_CTRL);
	if((r=qcom_dwc3_update_bits(wrapper->qscratch,QSCRATCH_SS_PHY_CTRL,ss_set,ss_clear))!=0){
		rollback_ss=qcom_dwc3_update_bits(wrapper->qscratch,QSCRATCH_SS_PHY_CTRL,ss_old&ss_mask,(~ss_old)&ss_mask);
		return rollback_ss?:r;
	}
	if((r=qcom_dwc3_update_bits(wrapper->qscratch,QSCRATCH_HS_PHY_CTRL,hs_set,hs_clear))==0){
		wrapper->vbus_override=enabled;
		wrapper->vbus_override_valid=true;
		return 0;
	}
	original=r;
	rollback_hs=qcom_dwc3_update_bits(wrapper->qscratch,QSCRATCH_HS_PHY_CTRL,hs_old&hs_mask,(~hs_old)&hs_mask);
	rollback_ss=qcom_dwc3_update_bits(wrapper->qscratch,QSCRATCH_SS_PHY_CTRL,ss_old&ss_mask,(~ss_old)&ss_mask);
	return rollback_hs?:rollback_ss?:original;
}

int qcom_dwc3_legacy_set_vbus_override(device*child,bool enabled){
	device*parent;
	qcom_dwc3_wrapper*wrapper;
	if(unlikely(!child||(parent=child->parent)==NULL))return ENODEV;
	if(
		!of_is_compatible(&parent->of,"qcom,dwc3")&&
		!of_is_compatible(&parent->of,"qcom,sdm845-dwc3")&&
		!of_is_compatible(&parent->of,"qcom,dwc-usb3-msm")
	)return ENODEV;
	if(unlikely(!(wrapper=parent->data)||!wrapper->qscratch))return EPROBE_DEFER;
	return qcom_dwc3_set_vbus_override(wrapper,enabled);
}

static int qcom_dwc3_child_device_mode(device*dev,bool*device_mode){
	const char*mode;
	fdt tree;
	int child,length;
	if(unlikely(!dev||!device_mode||(tree=of_node_get_fdt(&dev->of))==NULL))return EINVAL;
	fdt_for_each_subnode(child,tree,dev->of.node){
		if(fdt_node_check_compatible(tree,child,"snps,dwc3")!=0&&fdt_node_check_compatible(tree,child,"synopsys,dwc3")!=0)continue;
		mode=fdt_getprop(tree,child,"dr_mode",&length);
		if(!mode){
			/* The child role driver applies the live extcon state.  Do not
			 * assert a device-session override merely because an extcon is
			 * present: a host cable or a detached port must start cleanly. */
			*device_mode=false;
			return 0;
		}
		if(length<=0||strnlen(mode,(size_t)length)>=(size_t)length)return EINVAL;
		if(!strcmp(mode,"host"))*device_mode=false;
		else if(!strcmp(mode,"peripheral")||!strcmp(mode,"otg"))*device_mode=true;
		else return EINVAL;
		return 0;
	}
	return ENODEV;
}

static int qcom_dwc3_reset(qcom_dwc3_wrapper*wrapper){
	reset_control*reset=wrapper->resources.reset;
	int r;
	if(!reset)return 0;
	if((r=reset_control_assert(reset))!=0)return r;
	wrapper->resources.reset_deasserted=false;
	usleep(10);
	wrapper->resources.reset_deasserted = true;
	if((r=reset_control_deassert(reset))!=0)return r;
	wrapper->resources.reset_deasserted=true;
	return 0;
}

static int qcom_dwc3_cleanup(qcom_dwc3_wrapper *wrapper)
{
	int r;

	if (wrapper->vbus_override_valid && wrapper->vbus_override) {
		r = qcom_dwc3_set_vbus_override(wrapper, false);
		if (r)
			return r;
	}
	r = usb_hcd_resources_release_checked(&wrapper->resources);
	if (r)
		return r;
	if (wrapper->gdsc_enabled) {
		r = regulator_disable(wrapper->gdsc);
		if (r)
			return r;
		wrapper->gdsc_enabled = false;
	}
	regulator_put(wrapper->gdsc);
	wrapper->gdsc = NULL;
	qcom_dwc3_interconnect_release(&wrapper->interconnect);
	return 0;
}

static int qcom_dwc3_probe(device*dev){
	qcom_dwc3_wrapper*wrapper;
	device_mem*memory;
	bool device_mode;
	int r;
	if(unlikely(!dev||!(wrapper=dev->data)||!(memory=dev->res)))RET(EINVAL);
	/* Legacy Qualcomm bindings expose a second AHB2PHY resource.  The
	 * wrapper's core and QSCRATCH registers are in the first resource; keep
	 * the additional range available to child devices instead of rejecting
	 * the parent during probe. */
	if(!memory->length||memory->length<QSCRATCH_SIZE||memory->length>SIZE_MAX||memory->base>UINTN_MAX)return ERANGE;
	if(memory->base>(uint64_t)UINTN_MAX-memory->length)return EOVERFLOW;
	if (dev->remove_pending)
		return EBUSY;
	memzero(wrapper,sizeof(*wrapper));
	wrapper->base=(uint8_t*)(uintn_t)memory->base;
	wrapper->length=(size_t)memory->length;
	if(wrapper->length==QSCRATCH_SIZE)wrapper->qscratch=wrapper->base;
	else{
		if(wrapper->length<QSCRATCH_BASE_OFFSET||wrapper->length-QSCRATCH_BASE_OFFSET<QSCRATCH_SIZE)return ERANGE;
		wrapper->qscratch=wrapper->base+QSCRATCH_BASE_OFFSET;
	}
	dev_verbose(dev,"DWC3 resource-ok");
	dev_verbose(dev,"DWC3 mode-scan");
	if((r=qcom_dwc3_child_device_mode(dev,&device_mode))!=0){
		/* A flat legacy wrapper can be probed before its child is visible.
		 * The downstream binding defaults to host mode in that case. */
		if(r!=ENODEV)goto fail;
		device_mode=false;
	}
	dev_verbose(dev,"DWC3 mode: %s",device_mode?"device":"host");
	/* Paths may defer; take them before powering the controller so a retry does not cycle its GDSC. */
	dev_verbose(dev,"DWC3 wrapper interconnect setup begin");
	if((r=qcom_dwc3_interconnect_prepare(dev,&wrapper->interconnect))!=0)goto fail;
	dev_verbose(dev,"DWC3 wrapper interconnect setup complete");
	errno=0;
	wrapper->gdsc=regulator_get_optional(dev,"USB3_GDSC");
	if(!wrapper->gdsc&&errno!=ENODEV){
		r=errno?:EPROBE_DEFER;
		goto fail;
	}
	if(wrapper->gdsc){
		dev_verbose(dev,"DWC3 wrapper enable legacy GDSC begin");
		if((r=regulator_enable(wrapper->gdsc))!=0)goto fail;
		wrapper->gdsc_enabled=true;
		dev_verbose(dev,"DWC3 wrapper enable legacy GDSC complete");
	}else errno=0;
	dev_verbose(dev,"DWC3 wrapper clock and reset preparation begin");
	if((r=usb_hcd_resources_prepare(dev,&wrapper->resources,NULL,0))!=0)goto fail;
	dev_verbose(dev,"DWC3 wrapper clock and reset preparation complete");
	dev_verbose(dev,"DWC3 wrapper reset sequence begin");
	if((r=qcom_dwc3_reset(wrapper))!=0)goto fail;
	dev_verbose(dev,"DWC3 wrapper reset sequence complete");
	if(qcom_dwc3_of_bool(dev,"qcom,select-utmi-as-pipe-clk")){
		dev_verbose(dev,"DWC3 wrapper UTMI pipe clock selection begin");
		if((r=qcom_dwc3_select_utmi_clk(wrapper->qscratch))!=0)goto fail;
		dev_verbose(dev,"DWC3 wrapper UTMI pipe clock selection complete");
	}
	if(device_mode){
		dev_verbose(dev,"DWC3 wrapper VBUS override setup begin");
		if((r=qcom_dwc3_set_vbus_override(wrapper,true))!=0)goto fail;
		dev_verbose(dev,"DWC3 wrapper VBUS override setup complete");
	}
	dev_info(dev,"Qualcomm DWC3 wrapper resources enabled");
	return 0;
fail: {
	int cleanup = qcom_dwc3_cleanup(wrapper);

	if (cleanup) {
		dev->remove_pending = true;
		return cleanup;
	}
}
	return r;
}

static int qcom_dwc3_remove(device*dev){
	qcom_dwc3_wrapper*wrapper;
	int r;
	if(unlikely(!dev||!(wrapper=dev->data)))RET(EINVAL);
	r = qcom_dwc3_cleanup(wrapper);
	if (r)
		return r;
	wrapper->base=NULL;
	wrapper->qscratch=NULL;
	wrapper->length=0;
	return 0;
}

#endif
static of_match qcom_dwc3_of_match[]={
	/* SoC compatibles are shared by legacy and flat bindings. */
	{"qcom,dwc3",NULL},
	{"qcom,sdm845-dwc3",NULL},
	{"qcom,dwc-usb3-msm",NULL},
	{NULL,NULL},
};

#ifdef ACPI_DT_HOST
ACPI_DRIVER_HOST(dwc3_acpi,qcom_dwc3_of_match,false);
#else
extern const struct driver_acpi_ops dwc3_acpi;

static driver qcom_dwc3_driver={
	.acpi=&dwc3_acpi,
	.id="qcom-dwc3",
	.name="Qualcomm DWC3 wrapper",
	.type=DRIVER_GENERIC,
	.probe=qcom_dwc3_probe,
	.remove=qcom_dwc3_remove,
	.data_size=sizeof(qcom_dwc3_wrapper),
	.of=qcom_dwc3_of_match,
	.features={
		.mmio=true,
		.translatable=true,
	},
};

REGISTER_DRIVER(qcom_dwc3_driver);
#endif
