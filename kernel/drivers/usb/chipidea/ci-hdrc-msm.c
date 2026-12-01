// SPDX-License-Identifier: LGPL-3.0-or-later
/* Qualcomm ChipIdea controller and ULPI transport bootstrap. */

#include<defines.h>
#include<errno.h>
#include<limits.h>
#include<stdint.h>
#include<stddef.h>
#include<stdbool.h>
#include<string.h>
#include<libfdt.h>
#include<kernel/core/kernel.h>
#include<kernel/core/log.h>
#include<kernel/core/fdt.h>
#include<kernel/core/of.h>
#include<kernel/core/sections.h>
#include<kernel/core/initdata.h>
#include<kernel/core/driver.h>
#include<kernel/soc/clock.h>
#include<kernel/soc/reset.h>
#include<kernel/usb/ulpi.h>
#include<platform.h>
#include"ci.h"

static uint32_t ci_hdrc_rd(ci_hdrc*ci,volatile void*address){
	return ci->read32(ci->io_context,address);
}

static void ci_hdrc_wr(ci_hdrc*ci,volatile void*address,uint32_t value){
	ci->write32(ci->io_context,address,value);
}

static int ci_hdrc_mmio_window(device_mem*resource,volatile uint8_t**base,size_t*length){
	uint64_t address;
	if(unlikely(!resource||!base||!length))RET(EINVAL);
	address=resource->base;
	if(!address||!resource->length)RET(EINVAL);
	if(address>UINTN_MAX||resource->length>SIZE_MAX)RET(EOVERFLOW);
	if(address>(uint64_t)UINTN_MAX-resource->length)RET(EOVERFLOW);
	*base=(volatile uint8_t*)(uintn_t)address;
	*length=(size_t)resource->length;
	return 0;
}

int ci_hdrc_msm_parse_resources(device*dev,ci_hdrc*ci){
	device_mem*core,*vendor;
	volatile uint8_t*core_base,*vendor_base;
	size_t core_length,vendor_length;
	int r;
	if(unlikely(!dev||!ci||!(core=dev->res)||!(vendor=core->next)))RET(EINVAL);
	if((r=ci_hdrc_mmio_window(core,&core_base,&core_length)))return r;
	if((r=ci_hdrc_mmio_window(vendor,&vendor_base,&vendor_length)))return r;
	if(core_length<CI_CAP_OFFSET+8U||vendor_length<CI_MSM_HS_PHY_MIN_LENGTH)RET(ERANGE);
	ci->base=core_base;
	ci->base_length=core_length;
	ci->vendor=vendor_base;
	ci->vendor_length=vendor_length;
	ci->read32=ci_hdrc_mmio_read32;
	ci->write32=ci_hdrc_mmio_write32;
	ci->io_context=NULL;
	return 0;
}

int ci_hdrc_msm_por_reset(reset_controller*controller,uint32_t id){
	ci_hdrc*ci;
	volatile void*reg;
	uint32_t value;
	if(unlikely(!controller||!(ci=controller->private)||!ci->vendor))RET(EINVAL);
	if(id>1||!ci->read32||!ci->write32)RET(EINVAL);
	reg=ci->vendor+(id?CI_MSM_HS_PHY_SEC_CTRL:CI_MSM_HS_PHY_CTRL);
	if(ci->vendor_length<(id?CI_MSM_HS_PHY_SEC_CTRL:CI_MSM_HS_PHY_CTRL)+4U)
		RET(ERANGE);
	value=ci_hdrc_rd(ci,reg);
	ci_hdrc_wr(ci,reg,value|CI_MSM_HS_PHY_POR_ASSERT);
	usleep(12);
	ci_hdrc_wr(ci,reg,value&~CI_MSM_HS_PHY_POR_ASSERT);
	return 0;
}

/*
 * Boards that report VBUS through an extcon or a role switch have no
 * session-valid signal from the PHY; without this the controller stays
 * idle and never drives D+ even though the gadget is bound.
 */
static bool ci_hdrc_msm_session_valid_ctl(ci_hdrc*ci){
	fdt tree;
	int length;
	if(!ci||!ci->dev)return false;
	if(!(tree=of_node_get_fdt(&ci->dev->of)))return false;
	if(fdt_getprop(tree,ci->dev->of.node,"extcon",&length))return true;
	return fdt_getprop(tree,ci->dev->of.node,"usb-role-switch",&length)!=NULL;
}

int ci_hdrc_msm_ahb_config(ci_hdrc*ci){
	uint32_t value;
	if(unlikely(!ci||!ci->base||!ci->read32||!ci->write32))RET(EINVAL);
	if(ci->base_length<CI_MSM_HS_PHY_GENCONFIG_2+4U)RET(ERANGE);
	ci_hdrc_wr(ci,ci->base+CI_MSM_HS_PHY_AHB_MODE,0x8U);
	value=ci_hdrc_rd(ci,ci->base+CI_MSM_HS_PHY_GENCONFIG);
	ci_hdrc_wr(ci,ci->base+CI_MSM_HS_PHY_GENCONFIG,
		value&~CI_MSM_HS_PHY_TXFIFO_IDLE_FORCE_DIS);
	value=ci_hdrc_rd(ci,ci->base+CI_MSM_HS_PHY_GENCONFIG_2);
	value&=~CI_MSM_HS_PHY_ULPI_TX_PKT_EN_CLR_FIX;
	if(ci_hdrc_msm_session_valid_ctl(ci)){
		value|=CI_MSM_HS_PHY_SESS_VLD_CTRL_EN;
		if(ci->op&&ci->op_length>=CI_OP_USBCMD+sizeof(uint32_t)){
			uint32_t cmd=ci_hdrc_rd(ci,ci->op+CI_OP_USBCMD);
			ci_hdrc_wr(ci,ci->op+CI_OP_USBCMD,
				cmd|CI_USBCMD_HSPHY_SESS_VLD_CTRL);
		}
		dev_debug(ci->dev,
			  "session-valid control forced on for VBUS extcon");
	}
	ci_hdrc_wr(ci,ci->base+CI_MSM_HS_PHY_GENCONFIG_2,value);
	return 0;
}

static const reset_controller_ops ci_hdrc_msm_reset_ops={
	.reset=ci_hdrc_msm_por_reset,
};

int ci_hdrc_msm_reset_config(ci_hdrc*ci){
	int r;
	if((r=ci_host_phy_power_on(ci)))return r;
	if((r=ci_hw_phymode_ulpi(ci)))return r;
	if(device_trace_probe_enabled(ci->dev))device_trace_probe_printf(ci->dev,
		"ULPI after controller reset: function=%#x power=%#x misc=%#x",
		ci_ulpi_read(ci,0x04),ci_ulpi_read(ci,0x88),ci_ulpi_read(ci,0x96));
	return ci_hdrc_msm_ahb_config(ci);
}

static int ci_hdrc_msm_core_reset(ci_hdrc*ci){
	int r;
	if(!ci->core_reset)return 0;
	if((r=reset_control_assert(ci->core_reset)))return r;
	usleep(10000);
	return reset_control_deassert(ci->core_reset);
}

static int ci_hdrc_msm_cleanup(ci_hdrc*ci){
	int r;
	if(unlikely(!ci))RET(EINVAL);
	if(ci->role&&(r=ci_role_remove(ci->dev,ci)))return r;
	if(ci->host&&(r=ci_host_remove(ci->dev,ci)))return r;
	if(ci->ulpi){
		if((r=ulpi_unregister_interface(ci->ulpi)))return r;
		ci->ulpi=NULL;
	}
	if(ci->por_registered){
		if((r=reset_controller_unregister(&ci->por_reset)))return r;
		ci->por_registered=false;
	}
	if(ci->fs_enabled){
		clk_disable_unprepare(ci->fs_clk);
		ci->fs_enabled=false;
	}
	if(ci->iface_enabled){
		clk_disable_unprepare(ci->iface_clk);
		ci->iface_enabled=false;
	}
	if(ci->core_enabled){
		clk_disable_unprepare(ci->core_clk);
		ci->core_enabled=false;
	}
	if(ci->core_reset){
		reset_control_put(ci->core_reset);
		ci->core_reset=NULL;
	}
	if(ci->fs_clk){
		clk_put(ci->fs_clk);
		ci->fs_clk=NULL;
	}
	if(ci->iface_clk){
		clk_put(ci->iface_clk);
		ci->iface_clk=NULL;
	}
	if(ci->core_clk){
		clk_put(ci->core_clk);
		ci->core_clk=NULL;
	}
	ci->active=false;
	return 0;
}

static int ci_hdrc_msm_probe(device*dev){
	ci_hdrc*ci;
	fdt tree;
	int r;
	if(unlikely(!dev||!(ci=dev->data)))RET(EINVAL);
	if(dev->remove_pending)return EBUSY;
	memzero(ci,sizeof(*ci));
	ci->dev=dev;
	ci->reset_done=ci_hdrc_msm_reset_config;
	if((r=ci_hdrc_msm_parse_resources(dev,ci)))goto fail;
	if(!(ci->core_clk=clk_get(dev,"core"))){
		r=errno?:EPROBE_DEFER;
		goto fail;
	}
	if(!(ci->iface_clk=clk_get(dev,"iface"))){
		r=errno?:EPROBE_DEFER;
		goto fail;
	}
	errno=0;
	ci->fs_clk=clk_get_optional(dev,"fs");
	if(!ci->fs_clk&&errno){
		r=errno;
		goto fail;
	}
	if(!(ci->core_reset=reset_control_get(dev,"core"))){
		r=errno?:EPROBE_DEFER;
		goto fail;
	}
	tree=of_node_get_fdt(&dev->of);
	ci->por_reset=(reset_controller){
		.dev=dev,
		.of_fdt=tree,
		.of_node=dev->of.node,
		.ops=&ci_hdrc_msm_reset_ops,
		.private=ci,
		.count=2,
		.of_node_valid=tree!=NULL,
	};
	if((r=reset_controller_register(&ci->por_reset)))goto fail;
	ci->por_registered=true;
	if(ci->fs_clk){
		if((r=clk_prepare_enable(ci->fs_clk)))goto fail;
		ci->fs_enabled=true;
	}
	if((r=ci_hdrc_msm_core_reset(ci)))goto fail;
	if(ci->fs_enabled){
		clk_disable_unprepare(ci->fs_clk);
		ci->fs_enabled=false;
	}
	if((r=clk_prepare_enable(ci->core_clk)))goto fail;
	ci->core_enabled=true;
	if((r=clk_prepare_enable(ci->iface_clk)))goto fail;
	ci->iface_enabled=true;
	if((r=ci_hdrc_map(ci)))goto fail;
	if((r=ci_hdrc_msm_ahb_config(ci)))goto fail;
	if((r=ci_ulpi_register(ci)))goto fail;
	if((r=ci_host_probe(dev,ci)))goto fail;
	if((r=ci_role_probe(dev,ci)))goto fail;
	ci->active=true;
	dev_info(dev,"Qualcomm ChipIdea ULPI transport ready in %s role",
		usb_role_string(ci_role_active(ci->role)));
	return 0;
fail: {
	int cleanup=ci_hdrc_msm_cleanup(ci);
	if(cleanup){
		dev->remove_pending=true;
		return cleanup;
	}
}
	return r;
}

static int ci_hdrc_msm_remove(device*dev){
	ci_hdrc*ci;
	int r;
	if(unlikely(!dev||!(ci=dev->data)))RET(EINVAL);
	if((r=ci_hdrc_msm_cleanup(ci))){
		dev->remove_pending=true;
		return r;
	}
	memzero(ci,sizeof(*ci));
	return 0;
}

static of_match ci_hdrc_msm_of_match[]={
	{"qcom,ci-hdrc",NULL},
	{NULL,NULL},
};

static driver ci_hdrc_msm_driver={
	.id="qcom-ci-hdrc",
	.name="Qualcomm ChipIdea ULPI controller",
	.type=DRIVER_GENERIC,
	.probe=ci_hdrc_msm_probe,
	.remove=ci_hdrc_msm_remove,
	.data_size=sizeof(ci_hdrc),
	.of=ci_hdrc_msm_of_match,
	.features={
		.mmio=true,
		.translatable=true,
	},
};

REGISTER_DRIVER(ci_hdrc_msm_driver);
