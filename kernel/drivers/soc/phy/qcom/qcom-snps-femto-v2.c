/* SPDX-License-Identifier: GPL-2.0 */
/* Qualcomm Synopsys femto USB2 PHY v2, adapted from Linux mainline. */

#define TAG "qcom-snps-hsphy"
#include<defines.h>
#include<assert.h>
#include<errno.h>
#include<stdint.h>
#include<stddef.h>
#include<stdbool.h>
#include<stdlib.h>
#include<string.h>
#include<list.h>
#include<libfdt.h>
#include<kernel/core/fdt.h>
#include<kernel/core/of.h>
#include<kernel/core/log.h>
#include<kernel/mm/mmio.h>
#include<kernel/core/kernel.h>
#include<kernel/task/task.h>
#include<kernel/task/sync.h>
#include<kernel/core/sections.h>
#include<kernel/core/initdata.h>
#include<kernel/core/driver.h>
#include<kernel/soc/clock.h>
#include<kernel/soc/phy.h>
#include<kernel/power/regulator.h>
#include<kernel/soc/reset.h>
#include<platform.h>
#include"qcom-snps-femto.h"

static const char*const qcom_snps_hsphy_vreg_names[]={
	"vdda-pll","vdda33","vdda18",
};

static const char*const qcom_snps_hsphy_vendor_vreg_names[]={
	"vdd","vdda33","vdda18",
};

static const qcom_snps_femto_variant qcom_snps_femto_v1={};
static const qcom_snps_femto_variant qcom_snps_femto_7nm={
	.tuning_map=sc7280_snps_7nm_phy,
};
static const qcom_snps_femto_variant qcom_snps_femto_vendor={
	.vendor=true,
};

static device_mem*qcom_snps_named_resource(device*dev,const char*name){
	fdt tree=dev?of_node_get_fdt(&dev->of):NULL;
	device_mem*resource=dev?dev->res:NULL;
	int index;
	if(!tree||!name)return NULL;
	index=fdt_stringlist_search(tree,dev->of.node,"reg-names",name);
	if(index<0)return NULL;
	while(resource&&index--)resource=resource->next;
	return resource;
}

static bool qcom_snps_mmio_valid(const device_mem*resource,size_t length){
	return resource&&resource->base&&resource->length>=length&&
		resource->length<=SIZE_MAX&&resource->base<=UINTPTR_MAX&&
		resource->length<=UINTPTR_MAX-resource->base;
}

int qcom_snps_read_tuning(qcom_snps_hsphy*hsphy){
	const struct override_param_map*map;
	uint32_t raw;
	if(unlikely(!hsphy||!hsphy->dev))return EINVAL;
	memzero(hsphy->tuning,sizeof(hsphy->tuning));
	if(!(map=hsphy->tuning_map))return 0;
	for(unsigned i=0;i<NUM_HSPHY_TUNING_PARAMS&&map[i].prop_name;i++){
		const struct override_param*selected=NULL;
		int32_t value;
		unsigned shift;
		int count;
		count=of_count_u32(&hsphy->dev->of,map[i].prop_name);
		if(count==-FDT_ERR_NOTFOUND)continue;
		if(count!=1||of_read_u32(&hsphy->dev->of,map[i].prop_name,&raw)<0)
			return EINVAL;
		value=(int32_t)raw;
		for(unsigned j=0;j<map[i].table_size;j++)
			if(map[i].param_table[j].value==value){
				selected=&map[i].param_table[j];
				break;
			}
		if(!selected){
			dev_dbg(hsphy->dev,"unsupported tuning value %d for %s",
				value,map[i].prop_name);
			return EINVAL;
		}
		shift=(unsigned)__builtin_ctz((unsigned)map[i].param_mask);
		hsphy->tuning[i]=(phy_override_seq){
			.offset=map[i].reg_offset,
			.mask=map[i].param_mask,
			.value=(uint8_t)(selected->reg_val<<shift),
			.need_update=true,
		};
	}
	return 0;
}

int qcom_snps_read_overrides(qcom_snps_hsphy*hsphy){
	int count;
	if(unlikely(!hsphy||!hsphy->dev))return EINVAL;
	hsphy->override_count=0;
	count=of_count_u32(&hsphy->dev->of,"qcom,param-override-seq");
	if(count==-FDT_ERR_NOTFOUND)return 0;
	if(count<0||!count||(count&1)||
	   (unsigned)count/2U>QCOM_SNPS_FEMTO_MAX_OVERRIDES)return EINVAL;
	for(int i=0;i<count;i+=2){
		qcom_snps_femto_override*pair;
		uint32_t value,offset;
		if(of_read_u32_index(&hsphy->dev->of,"qcom,param-override-seq",
			i,&value)<0||of_read_u32_index(&hsphy->dev->of,
			"qcom,param-override-seq",i+1,&offset)<0)return EINVAL;
		if((offset&3U)||offset>hsphy->length||
		   sizeof(uint32_t)>hsphy->length-offset)return EINVAL;
		pair=&hsphy->overrides[hsphy->override_count++];
		pair->value=value;
		pair->offset=offset;
	}
	return 0;
}

static void qcom_snps_hsphy_update(
	qcom_snps_hsphy*hsphy,
	uint32_t offset,uint32_t mask,uint32_t value
){
	uint32_t reg=mmio_read32(hsphy->base+offset);
	reg=(reg&~mask)|(value&mask);
	mmio_write32(hsphy->base+offset,reg);
	(void)mmio_read32(hsphy->base+offset);
}

static int qcom_snps_enable_regulators(qcom_snps_hsphy*hsphy){
	int r;
	for(unsigned i=0;i<ARRAYLEN(hsphy->vregs);i++){
		if((r=regulator_enable(hsphy->vregs[i]))!=0){
			while(i)(void)regulator_disable(hsphy->vregs[--i]);
			return r;
		}
	}
	return 0;
}

static void qcom_snps_disable_regulators(qcom_snps_hsphy*hsphy){
	for(unsigned i=ARRAYLEN(hsphy->vregs);i;i--)
		(void)regulator_disable(hsphy->vregs[i-1]);
}

static int qcom_snps_enable_clocks(qcom_snps_hsphy*hsphy){
	clk*clocks[3];
	unsigned count=0;
	int r;
	if(hsphy->variant->vendor){
		if(hsphy->ref_clk_src)clocks[count++]=hsphy->ref_clk_src;
		if(hsphy->ref_clk)clocks[count++]=hsphy->ref_clk;
	}else clocks[count++]=hsphy->ref_clk;
	if(hsphy->cfg_ahb_clk)clocks[count++]=hsphy->cfg_ahb_clk;
	for(unsigned i=0;i<count;i++)
		if((r=clk_prepare_enable(clocks[i]))!=0){
			while(i)(void)clk_disable_unprepare(clocks[--i]);
			return r;
		}
	return 0;
}

static void qcom_snps_disable_clocks(qcom_snps_hsphy*hsphy){
	if(hsphy->variant->vendor){
		if(hsphy->cfg_ahb_clk)clk_disable_unprepare(hsphy->cfg_ahb_clk);
		if(hsphy->ref_clk)clk_disable_unprepare(hsphy->ref_clk);
		if(hsphy->ref_clk_src)clk_disable_unprepare(hsphy->ref_clk_src);
	}else{
		clk_disable_unprepare(hsphy->ref_clk);
		if(hsphy->cfg_ahb_clk)clk_disable_unprepare(hsphy->cfg_ahb_clk);
	}
}

int qcom_snps_hsphy_init(phy*lane){
	qcom_snps_hsphy*hsphy=lane?lane->private:NULL;
	int r;
	if(unlikely(!hsphy||!hsphy->reset))return EINVAL;
	if(hsphy->initialized)return EBUSY;
	if((r=qcom_snps_enable_regulators(hsphy))!=0)return r;
	if((r=qcom_snps_enable_clocks(hsphy))!=0)goto fail_regulators;
	if((r=reset_control_assert(hsphy->reset))!=0)goto fail_clocks;
	usleep(125);
	if((r=reset_control_deassert(hsphy->reset))!=0)goto fail_reset_asserted;
	qcom_snps_hsphy_update(hsphy,USB2_PHY_USB_PHY_CFG0,
		UTMI_PHY_CMN_CTRL_OVERRIDE_EN,UTMI_PHY_CMN_CTRL_OVERRIDE_EN);
	qcom_snps_hsphy_update(hsphy,USB2_PHY_USB_PHY_UTMI_CTRL5,POR,POR);
	qcom_snps_hsphy_update(hsphy,USB2_PHY_USB_PHY_HS_PHY_CTRL_COMMON0,FSEL_MASK,0);
	qcom_snps_hsphy_update(hsphy,USB2_PHY_USB_PHY_HS_PHY_CTRL_COMMON1,PLLBTUNE,PLLBTUNE);
	qcom_snps_hsphy_update(hsphy,USB2_PHY_USB_PHY_REFCLK_CTRL,REFCLK_SEL_MASK,REFCLK_SEL_DEFAULT);
	qcom_snps_hsphy_update(hsphy,USB2_PHY_USB_PHY_HS_PHY_CTRL_COMMON1,VBUSVLDEXTSEL0,VBUSVLDEXTSEL0);
	qcom_snps_hsphy_update(hsphy,USB2_PHY_USB_PHY_HS_PHY_CTRL1,VBUSVLDEXT0,VBUSVLDEXT0);
	for(unsigned i=0;i<hsphy->override_count;i++){
		qcom_snps_femto_override*pair=&hsphy->overrides[i];
		mmio_write32(hsphy->base+pair->offset,pair->value);
		(void)mmio_read32(hsphy->base+pair->offset);
	}
	for(unsigned i=0;i<ARRAYLEN(hsphy->tuning);i++)
		if(hsphy->tuning[i].need_update)
			qcom_snps_hsphy_update(hsphy,hsphy->tuning[i].offset,
				hsphy->tuning[i].mask,hsphy->tuning[i].value);
	qcom_snps_hsphy_update(hsphy,USB2_PHY_USB_PHY_HS_PHY_CTRL_COMMON2,VREGBYPASS,VREGBYPASS);
	qcom_snps_hsphy_update(hsphy,USB2_PHY_USB_PHY_HS_PHY_CTRL2,
		USB2_SUSPEND_N_SEL|USB2_SUSPEND_N,
		USB2_SUSPEND_N_SEL|USB2_SUSPEND_N);
	qcom_snps_hsphy_update(hsphy,USB2_PHY_USB_PHY_UTMI_CTRL0,SLEEPM,SLEEPM);
	qcom_snps_hsphy_update(hsphy,USB2_PHY_USB_PHY_HS_PHY_CTRL_COMMON0,SIDDQ,0);
	qcom_snps_hsphy_update(hsphy,USB2_PHY_USB_PHY_UTMI_CTRL5,POR,0);
	qcom_snps_hsphy_update(hsphy,USB2_PHY_USB_PHY_HS_PHY_CTRL2,USB2_SUSPEND_N_SEL,0);
	qcom_snps_hsphy_update(hsphy,USB2_PHY_USB_PHY_CFG0,UTMI_PHY_CMN_CTRL_OVERRIDE_EN,0);
	hsphy->initialized=true;
	return 0;
fail_reset_asserted:
	(void)reset_control_assert(hsphy->reset);
fail_clocks:
	qcom_snps_disable_clocks(hsphy);
fail_regulators:
	qcom_snps_disable_regulators(hsphy);
	return r;
}

void qcom_snps_hsphy_exit(phy*lane){
	qcom_snps_hsphy*hsphy=lane?lane->private:NULL;
	if(!hsphy||!hsphy->initialized)return;
	(void)reset_control_assert(hsphy->reset);
	qcom_snps_disable_clocks(hsphy);
	qcom_snps_disable_regulators(hsphy);
	hsphy->initialized=false;
}

static int qcom_snps_hsphy_set_mode(
	phy*lane,phy_mode mode,
	unsigned submode
){
	qcom_snps_hsphy*hsphy=lane?lane->private:NULL;
	(void)submode;
	if(unlikely(!hsphy))return EINVAL;
	if(mode<PHY_MODE_USB_HOST||mode>PHY_MODE_USB_OTG)return ENOTSUP;
	hsphy->mode=mode;
	return 0;
}

static const phy_ops qcom_snps_hsphy_ops={
	.init=qcom_snps_hsphy_init,
	.exit=qcom_snps_hsphy_exit,
	.set_mode=qcom_snps_hsphy_set_mode,
};

void qcom_snps_put_resources(qcom_snps_hsphy*hsphy){
	if(!hsphy)return;
	for(unsigned i=0;i<ARRAYLEN(hsphy->vregs);i++){
		regulator_put(hsphy->vregs[i]);
		hsphy->vregs[i]=NULL;
	}
	reset_control_put(hsphy->reset),hsphy->reset=NULL;
	clk_put(hsphy->ref_clk),hsphy->ref_clk=NULL;
	clk_put(hsphy->ref_clk_src),hsphy->ref_clk_src=NULL;
	clk_put(hsphy->cfg_ahb_clk),hsphy->cfg_ahb_clk=NULL;
	hsphy->eud_enable=NULL;
}

int qcom_snps_hsphy_parse_resources(qcom_snps_hsphy*hsphy){
	const char*const*vreg_names;
	device_mem*resource;
	int r;
	if(unlikely(!hsphy||!hsphy->dev||!hsphy->variant))return EINVAL;
	hsphy->dev->data=hsphy;
	resource=hsphy->variant->vendor?
		qcom_snps_named_resource(hsphy->dev,"hsusb_phy_base"):
		hsphy->dev->res;
	if(!qcom_snps_mmio_valid(resource,
		USB2_PHY_USB_PHY_REFCLK_CTRL+sizeof(uint32_t)))return EINVAL;
	hsphy->base=(uint8_t*)(uintptr_t)resource->base;
	hsphy->length=(size_t)resource->length;
	if(hsphy->variant->vendor){
		hsphy->eud_enable=qcom_snps_named_resource(
			hsphy->dev,"eud_enable_reg");
		if(hsphy->eud_enable&&!qcom_snps_mmio_valid(
			hsphy->eud_enable,sizeof(uint32_t)))return EINVAL;
	}
	if((r=qcom_snps_read_tuning(hsphy))!=0)return r;
	if(hsphy->variant->vendor&&(r=qcom_snps_read_overrides(hsphy))!=0)
		return r;
	if(hsphy->variant->vendor){
		hsphy->ref_clk_src=clk_get(hsphy->dev,"ref_clk_src");
		if(!hsphy->ref_clk_src){r=errno?:EPROBE_DEFER;goto fail;}
		hsphy->ref_clk=clk_get_optional(hsphy->dev,"ref_clk");
		if(!hsphy->ref_clk&&errno){r=errno;goto fail;}
		hsphy->cfg_ahb_clk=clk_get_optional(hsphy->dev,"cfg_ahb_clk");
		if(!hsphy->cfg_ahb_clk&&errno){r=errno;goto fail;}
	}else{
		hsphy->cfg_ahb_clk=clk_get_optional(hsphy->dev,"cfg_ahb");
		if(!hsphy->cfg_ahb_clk&&errno){r=errno;goto fail;}
		hsphy->ref_clk=clk_get(hsphy->dev,"ref");
		if(!hsphy->ref_clk){r=errno?:EPROBE_DEFER;goto fail;}
	}
	hsphy->reset=reset_control_get(hsphy->dev,
		hsphy->variant->vendor?"phy_reset":NULL);
	if(!hsphy->reset){r=errno?:EPROBE_DEFER;goto fail;}
	vreg_names=hsphy->variant->vendor?
		qcom_snps_hsphy_vendor_vreg_names:qcom_snps_hsphy_vreg_names;
	for(unsigned i=0;i<ARRAYLEN(hsphy->vregs);i++){
		hsphy->vregs[i]=regulator_get(hsphy->dev,vreg_names[i]);
		if(!hsphy->vregs[i]){r=errno?:EPROBE_DEFER;goto fail;}
	}
	return 0;
fail:
	qcom_snps_put_resources(hsphy);
	return r;
}

static int qcom_snps_hsphy_probe(device*dev){
	qcom_snps_hsphy*hsphy;
	const qcom_snps_femto_variant*variant;
	int r;
	if(unlikely(!dev||!(hsphy=dev->data)||!dev->of.match))return EINVAL;
	variant=dev->of.match->data;
	if(unlikely(!variant))return EINVAL;
	hsphy->dev=dev;
	hsphy->variant=variant;
	hsphy->tuning_map=variant->tuning_map;
	if((r=qcom_snps_hsphy_parse_resources(hsphy))!=0)return r;
	hsphy->lane=(phy){.dev=dev,.ops=&qcom_snps_hsphy_ops,.private=hsphy};
	hsphy->lanes[0]=&hsphy->lane;
	hsphy->provider=(phy_provider){
		.dev=dev,
		.phys=hsphy->lanes,
		.count=1,
		.cells=0,
	};
	if((r=phy_provider_register(&hsphy->provider))!=0)goto fail;
	dev_info(dev,"Qualcomm SNPS femto USB2 PHY registered");
	return 0;
fail:
	qcom_snps_put_resources(hsphy);
	return r;
}

static const of_match qcom_snps_hsphy_of_match[]={
	{"qcom,sm8150-usb-hs-phy",&qcom_snps_femto_v1},
	{"qcom,usb-snps-hs-5nm-phy",&qcom_snps_femto_v1},
	{"qcom,usb-snps-hs-7nm-phy",&qcom_snps_femto_7nm},
	{"qcom,usb-snps-femto-v2-phy",&qcom_snps_femto_v1},
	{"qcom,usb-hsphy-snps-femto",&qcom_snps_femto_vendor},
	{NULL,NULL},
};

static driver qcom_snps_hsphy_driver={
	.id="qcom-snps-femto-v2",
	.name="Qualcomm SNPS femto USB2 PHY v2",
	.type=DRIVER_GENERIC,
	.data_size=sizeof(qcom_snps_hsphy),
	.probe=qcom_snps_hsphy_probe,
	.of=(of_match*)qcom_snps_hsphy_of_match,
	.features={
		.mmio=true,
		.translatable=true,
	},
};

REGISTER_DRIVER(qcom_snps_hsphy_driver);
