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

typedef struct phy_override_seq{
	uint8_t offset;
	uint8_t value;
	uint8_t mask;
	bool need_update;
}phy_override_seq;

#include"qcom-snps-femto-data.h"

typedef struct qcom_snps_hsphy{
	device*dev;
	uint8_t*base;
	size_t length;
	clk*cfg_ahb_clk;
	clk*ref_clk;
	reset_control*reset;
	regulator*vregs[3];
	const struct override_param_map*tuning_map;
	phy_override_seq tuning[NUM_HSPHY_TUNING_PARAMS];
	phy lane;
	phy*lanes[1];
	phy_provider provider;
	phy_mode mode;
	bool initialized;
}qcom_snps_hsphy;

static const char*const qcom_snps_hsphy_vreg_names[]={
	"vdda-pll","vdda33","vdda18",
};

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
	int r;
	if(hsphy->cfg_ahb_clk&&(r=clk_prepare_enable(hsphy->cfg_ahb_clk))!=0)return r;
	if((r=clk_prepare_enable(hsphy->ref_clk))!=0){
		if(hsphy->cfg_ahb_clk)clk_disable_unprepare(hsphy->cfg_ahb_clk);
		return r;
	}
	return 0;
}

static void qcom_snps_disable_clocks(qcom_snps_hsphy*hsphy){
	clk_disable_unprepare(hsphy->ref_clk);
	if(hsphy->cfg_ahb_clk)clk_disable_unprepare(hsphy->cfg_ahb_clk);
}

static int qcom_snps_hsphy_init(phy*lane){
	qcom_snps_hsphy*hsphy=lane?lane->private:NULL;
	int r;
	if(unlikely(!hsphy))return EINVAL;
	if((r=qcom_snps_enable_regulators(hsphy))!=0)return r;
	if((r=qcom_snps_enable_clocks(hsphy))!=0)goto fail_regulators;
	if((r=reset_control_assert(hsphy->reset))!=0)goto fail_clocks;
	usleep(125);
	if((r=reset_control_deassert(hsphy->reset))!=0)goto fail_clocks;
	qcom_snps_hsphy_update(hsphy,USB2_PHY_USB_PHY_CFG0,UTMI_PHY_CMN_CTRL_OVERRIDE_EN,UTMI_PHY_CMN_CTRL_OVERRIDE_EN);
	qcom_snps_hsphy_update(hsphy,USB2_PHY_USB_PHY_UTMI_CTRL5,POR,POR);
	qcom_snps_hsphy_update(hsphy,USB2_PHY_USB_PHY_HS_PHY_CTRL_COMMON0,FSEL_MASK,0);
	qcom_snps_hsphy_update(hsphy,USB2_PHY_USB_PHY_HS_PHY_CTRL_COMMON1,PLLBTUNE,PLLBTUNE);
	qcom_snps_hsphy_update(hsphy,USB2_PHY_USB_PHY_REFCLK_CTRL,REFCLK_SEL_MASK,REFCLK_SEL_DEFAULT);
	qcom_snps_hsphy_update(hsphy,USB2_PHY_USB_PHY_HS_PHY_CTRL_COMMON1,VBUSVLDEXTSEL0,VBUSVLDEXTSEL0);
	qcom_snps_hsphy_update(hsphy,USB2_PHY_USB_PHY_HS_PHY_CTRL1,VBUSVLDEXT0,VBUSVLDEXT0);
	for(unsigned i=0;i<ARRAYLEN(hsphy->tuning);i++)
		if(hsphy->tuning[i].need_update)
			qcom_snps_hsphy_update(hsphy,hsphy->tuning[i].offset,hsphy->tuning[i].mask,hsphy->tuning[i].value);
	qcom_snps_hsphy_update(hsphy,USB2_PHY_USB_PHY_HS_PHY_CTRL_COMMON2,VREGBYPASS,VREGBYPASS);
	qcom_snps_hsphy_update(hsphy,USB2_PHY_USB_PHY_HS_PHY_CTRL2,USB2_SUSPEND_N_SEL|USB2_SUSPEND_N,USB2_SUSPEND_N_SEL|USB2_SUSPEND_N);
	qcom_snps_hsphy_update(hsphy,USB2_PHY_USB_PHY_UTMI_CTRL0,SLEEPM,SLEEPM);
	qcom_snps_hsphy_update(hsphy,USB2_PHY_USB_PHY_HS_PHY_CTRL_COMMON0,SIDDQ,0);
	qcom_snps_hsphy_update(hsphy,USB2_PHY_USB_PHY_UTMI_CTRL5,POR,0);
	qcom_snps_hsphy_update(hsphy,USB2_PHY_USB_PHY_HS_PHY_CTRL2,USB2_SUSPEND_N_SEL,0);
	qcom_snps_hsphy_update(hsphy,USB2_PHY_USB_PHY_CFG0,UTMI_PHY_CMN_CTRL_OVERRIDE_EN,0);
	hsphy->initialized=true;
	return 0;
fail_clocks:
	qcom_snps_disable_clocks(hsphy);
fail_regulators:
	qcom_snps_disable_regulators(hsphy);
	return r;
}

static void qcom_snps_hsphy_exit(phy*lane){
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

static void qcom_snps_read_tuning(qcom_snps_hsphy*hsphy){
	const struct override_param_map*map=hsphy->tuning_map;
	uint32_t raw;
	if(!map)return;
	for(unsigned i=0;i<NUM_HSPHY_TUNING_PARAMS&&map[i].prop_name;i++){
		const struct override_param*selected;
		int32_t value;
		unsigned shift;
		if(of_read_u32(&hsphy->dev->of,map[i].prop_name,&raw)<0)continue;
		value=(int32_t)raw;
		selected=&map[i].param_table[map[i].table_size-1];
		for(unsigned j=0;j+1<map[i].table_size;j++)
			if(map[i].param_table[j].value==value){
				selected=&map[i].param_table[j];
				break;
			}
		shift=(unsigned)__builtin_ctz((unsigned)map[i].param_mask);
		hsphy->tuning[i]=(phy_override_seq){
			.offset=map[i].reg_offset,
			.mask=map[i].param_mask,
			.value=(uint8_t)(selected->reg_val<<shift),
			.need_update=true,
		};
	}
}

static void qcom_snps_put_resources(qcom_snps_hsphy*hsphy){
	for(unsigned i=0;i<ARRAYLEN(hsphy->vregs);i++){
		regulator_put(hsphy->vregs[i]);
		hsphy->vregs[i]=NULL;
	}
	reset_control_put(hsphy->reset),hsphy->reset=NULL;
	clk_put(hsphy->ref_clk),hsphy->ref_clk=NULL;
	clk_put(hsphy->cfg_ahb_clk),hsphy->cfg_ahb_clk=NULL;
}

static int qcom_snps_hsphy_probe(device*dev){
	qcom_snps_hsphy*hsphy;
	int r;
	if(unlikely(!dev||!(hsphy=dev->data)||!dev->res))return EINVAL;
	if(unlikely(dev->res->length<USB2_PHY_USB_PHY_REFCLK_CTRL+4||dev->res->length>SIZE_MAX))return EINVAL;
	hsphy->dev=dev,hsphy->base=(uint8_t*)(uintptr_t)dev->res->base;
	hsphy->length=(size_t)dev->res->length;
	hsphy->tuning_map=dev->of.match?dev->of.match->data:NULL;
	hsphy->cfg_ahb_clk=clk_get_optional(dev,"cfg_ahb");
	if(!hsphy->cfg_ahb_clk&&errno)return errno;
	hsphy->ref_clk=clk_get(dev,"ref");
	if(!hsphy->ref_clk){
		r=errno?:EPROBE_DEFER;
		goto fail;
	}
	hsphy->reset=reset_control_get(dev,NULL);
	if(!hsphy->reset){
		r=errno?:EPROBE_DEFER;
		goto fail;
	}
	for(unsigned i=0;i<ARRAYLEN(hsphy->vregs);i++){
		hsphy->vregs[i]=regulator_get(dev,qcom_snps_hsphy_vreg_names[i]);
		if(!hsphy->vregs[i]){
			r=errno?:EPROBE_DEFER;
			goto fail;
		}
	}
	qcom_snps_read_tuning(hsphy);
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
	{"qcom,sm8150-usb-hs-phy",NULL},
	{"qcom,usb-snps-hs-5nm-phy",NULL},
	{"qcom,usb-snps-hs-7nm-phy",sc7280_snps_7nm_phy},
	{"qcom,usb-snps-femto-v2-phy",NULL},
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
