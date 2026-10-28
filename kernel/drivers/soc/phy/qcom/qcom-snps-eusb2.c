/* SPDX-License-Identifier: LGPL-3.0-or-later */
/* Qualcomm Synopsys eUSB2 PHY, adapted from Linux mainline. */

#define TAG "qcom-snps-eusb2"
#include<defines.h>
#include<assert.h>
#include<errno.h>
#include<limits.h>
#include<stdint.h>
#include<stddef.h>
#include<stdbool.h>
#include<stdlib.h>
#include<string.h>
#include<list.h>
#include<libfdt.h>
#include<kernel/core/fdt.h>
#include<kernel/core/of.h>
#include<kernel/core/kernel.h>
#include<kernel/core/log.h>
#include<kernel/mm/mmio.h>
#include<kernel/task/task.h>
#include<kernel/core/sections.h>
#include<kernel/core/initdata.h>
#include<kernel/core/driver.h>
#include<kernel/soc/clock.h>
#include<kernel/soc/phy.h>
#include<kernel/power/regulator.h>
#include<kernel/soc/reset.h>
#include<platform.h>
#include"qcom-snps-eusb2.h"

#define EUSB2_UTMI_CTRL0          0x03cU
#define EUSB2_UTMI_SLEEP          BIT(0)
#define EUSB2_UTMI_CTRL5          0x050U
#define EUSB2_UTMI_POR            BIT(1)
#define EUSB2_HS_CTRL_COMMON0     0x054U
#define EUSB2_PHY_ENABLE          BIT(0)
#define EUSB2_SIDDQ_SEL           BIT(1)
#define EUSB2_SIDDQ               BIT(2)
#define EUSB2_RETENABLEN          BIT(3)
#define EUSB2_FSEL_MASK           (0x7U<<4)
#define EUSB2_CFG_CTRL1           0x058U
#define EUSB2_PLL_CPBIAS_MASK     (0x7fU<<1)
#define EUSB2_CFG_CTRL2           0x05cU
#define EUSB2_PLL_FB_DIV_7_0      (0xffU<<0)
#define EUSB2_CFG_CTRL3           0x060U
#define EUSB2_PLL_FB_DIV_11_8     (0xfU<<0)
#define EUSB2_PLL_REF_DIV         (0xfU<<4)
#define EUSB2_HS_CTRL2            0x064U
#define EUSB2_VBUS_DET_EXT_SEL    BIT(4)
#define EUSB2_SUSPEND_N            BIT(2)
#define EUSB2_SUSPEND_N_SEL        BIT(3)
#define EUSB2_CFG_CTRL4           0x068U
#define EUSB2_PLL_GMP_MASK        (0x3U<<0)
#define EUSB2_PLL_INT_MASK        (0x3fU<<2)
#define EUSB2_CFG_CTRL5           0x06cU
#define EUSB2_PLL_PROP_MASK       (0x1fU<<0)
#define EUSB2_PLL_VREF_MASK       (0x3U<<6)
#define EUSB2_CFG_CTRL6           0x070U
#define EUSB2_PLL_VCO_MASK        (0x7U<<0)
#define EUSB2_CFG_CTRL8           0x078U
#define EUSB2_TX_HS_VREF_MASK     (0x7U<<3)
#define EUSB2_TX_HS_XV_MASK       (0x3U<<6)
#define EUSB2_CFG_CTRL9           0x07cU
#define EUSB2_TX_PREEMP_MASK      (0x7U<<0)
#define EUSB2_TX_RES_MASK         (0x3U<<3)
#define EUSB2_TX_RISE_MASK        (0x3U<<5)
#define EUSB2_CFG0                0x094U
#define EUSB2_CMN_OVERRIDE        BIT(1)
#define EUSB2_UTMI_CMN_CTRL0      0x098U
#define EUSB2_TESTBURNIN          BIT(6)
#define EUSB2_FSEL_SEL            0x0b8U
#define EUSB2_FSEL_SELECT         BIT(0)
#define EUSB2_APB_ACCESS_CMD      0x130U
#define EUSB2_APB_LOGIC_RESET     BIT(2)
#define EUSB2_LAST_REGISTER       EUSB2_APB_ACCESS_CMD

typedef struct qcom_eusb2_refclk{
	uint64_t frequency;
	uint32_t fsel;
	uint32_t div_7_0;
	uint32_t div_11_8;
}qcom_eusb2_refclk;

static const char*const qcom_snps_eusb2_supplies[2]={"vdd","vdda12"};
static const qcom_snps_eusb2_variant qcom_snps_eusb2_v1={};
static const qcom_snps_eusb2_variant qcom_snps_eusb2_legacy={.legacy=true};

static const qcom_eusb2_refclk qcom_eusb2_refclocks[]={
	{19200000,0,0x90,0x1},
	{38400000,0x4,0xc8,0x0},
};

static int qcom_snps_eusb2_update(qcom_snps_eusb2*phy,uint32_t offset,uint32_t mask,uint32_t value){
	uint32_t current;
	if(offset>phy->length||sizeof(uint32_t)>phy->length-offset)return EFAULT;
	current=mmio_read32(phy->base+offset);
	current=(current&~mask)|(value&mask);
	mmio_write32(phy->base+offset,current);
	(void)mmio_read32(phy->base+offset);
	return 0;
}

static int qcom_snps_eusb2_ref_init(qcom_snps_eusb2*phy){
	uint64_t frequency=clk_get_rate(phy->ref_clk_src?phy->ref_clk_src:phy->ref_clk);
	const qcom_eusb2_refclk*config=NULL;
	int r;
	for(unsigned i=0;i<ARRAY_SIZE(qcom_eusb2_refclocks);i++)
		if(qcom_eusb2_refclocks[i].frequency==frequency){
			config=&qcom_eusb2_refclocks[i];
			break;
		}
	if(!config){
		dev_err(phy->dev,"unsupported eUSB2 reference clock %"FMT_U64,frequency);
		return EINVAL;
	}
	if((r=qcom_snps_eusb2_update(phy,EUSB2_HS_CTRL_COMMON0,EUSB2_FSEL_MASK,config->fsel<<4))!=0)return r;
	if((r=qcom_snps_eusb2_update(phy,EUSB2_CFG_CTRL2,EUSB2_PLL_FB_DIV_7_0,config->div_7_0))!=0)return r;
	if((r=qcom_snps_eusb2_update(phy,EUSB2_CFG_CTRL3,EUSB2_PLL_FB_DIV_11_8,config->div_11_8))!=0)return r;
	return qcom_snps_eusb2_update(phy,EUSB2_CFG_CTRL3,EUSB2_PLL_REF_DIV,0);
}

static int qcom_snps_eusb2_defaults(qcom_snps_eusb2*phy){
	int r;
	if((r=qcom_snps_eusb2_update(phy,EUSB2_CFG_CTRL9,EUSB2_TX_PREEMP_MASK,0))!=0)return r;
	if((r=qcom_snps_eusb2_update(phy,EUSB2_CFG_CTRL9,EUSB2_TX_RISE_MASK,0x2<<5))!=0)return r;
	if((r=qcom_snps_eusb2_update(phy,EUSB2_CFG_CTRL9,EUSB2_TX_RES_MASK,0x1<<3))!=0)return r;
	if((r=qcom_snps_eusb2_update(phy,EUSB2_CFG_CTRL8,EUSB2_TX_HS_VREF_MASK,0x3<<3))!=0)return r;
	return qcom_snps_eusb2_update(phy,EUSB2_CFG_CTRL8,EUSB2_TX_HS_XV_MASK,0);
}

int qcom_snps_eusb2_hw_init(qcom_snps_eusb2*phy){
	int r;
	if((r=qcom_snps_eusb2_update(phy,EUSB2_CFG0,EUSB2_CMN_OVERRIDE,EUSB2_CMN_OVERRIDE))!=0)return r;
	if((r=qcom_snps_eusb2_update(phy,EUSB2_UTMI_CTRL5,EUSB2_UTMI_POR,EUSB2_UTMI_POR))!=0)return r;
	if(phy->data->legacy)usleep(10);
	if((r=qcom_snps_eusb2_update(phy,EUSB2_HS_CTRL_COMMON0,EUSB2_PHY_ENABLE|EUSB2_RETENABLEN,EUSB2_PHY_ENABLE|EUSB2_RETENABLEN))!=0)return r;
	if((r=qcom_snps_eusb2_update(phy,EUSB2_APB_ACCESS_CMD,EUSB2_APB_LOGIC_RESET,EUSB2_APB_LOGIC_RESET))!=0)return r;
	if((r=qcom_snps_eusb2_update(phy,EUSB2_UTMI_CMN_CTRL0,EUSB2_TESTBURNIN,0))!=0)return r;
	if((r=qcom_snps_eusb2_update(phy,EUSB2_FSEL_SEL,EUSB2_FSEL_SELECT,EUSB2_FSEL_SELECT))!=0)return r;
	if((r=qcom_snps_eusb2_ref_init(phy))!=0)return r;
	if((r=qcom_snps_eusb2_update(
		phy,EUSB2_CFG_CTRL1,EUSB2_PLL_CPBIAS_MASK,
		phy->data->legacy?1U<<1:0
	))!=0)return r;
	if((r=qcom_snps_eusb2_update(phy,EUSB2_CFG_CTRL4,EUSB2_PLL_INT_MASK,0x8<<2))!=0)return r;
	if((r=qcom_snps_eusb2_update(phy,EUSB2_CFG_CTRL4,EUSB2_PLL_GMP_MASK,0x1))!=0)return r;
	if((r=qcom_snps_eusb2_update(phy,EUSB2_CFG_CTRL5,EUSB2_PLL_PROP_MASK,0x10))!=0)return r;
	if((r=qcom_snps_eusb2_update(phy,EUSB2_CFG_CTRL6,EUSB2_PLL_VCO_MASK,0))!=0)return r;
	if((r=qcom_snps_eusb2_update(phy,EUSB2_CFG_CTRL5,EUSB2_PLL_VREF_MASK,0x1<<6))!=0)return r;
	if((r=qcom_snps_eusb2_update(phy,EUSB2_HS_CTRL2,EUSB2_VBUS_DET_EXT_SEL,EUSB2_VBUS_DET_EXT_SEL))!=0)return r;
	if((r=qcom_snps_eusb2_defaults(phy))!=0)return r;
	if((r=qcom_snps_eusb2_update(phy,EUSB2_HS_CTRL2,EUSB2_SUSPEND_N_SEL|EUSB2_SUSPEND_N,EUSB2_SUSPEND_N_SEL|EUSB2_SUSPEND_N))!=0)return r;
	if((r=qcom_snps_eusb2_update(phy,EUSB2_UTMI_CTRL0,EUSB2_UTMI_SLEEP,EUSB2_UTMI_SLEEP))!=0)return r;
	if((r=qcom_snps_eusb2_update(phy,EUSB2_HS_CTRL_COMMON0,EUSB2_SIDDQ_SEL,EUSB2_SIDDQ_SEL))!=0)return r;
	if((r=qcom_snps_eusb2_update(phy,EUSB2_HS_CTRL_COMMON0,EUSB2_SIDDQ,0))!=0)return r;
	if((r=qcom_snps_eusb2_update(phy,EUSB2_UTMI_CTRL5,EUSB2_UTMI_POR,0))!=0)return r;
	if((r=qcom_snps_eusb2_update(phy,EUSB2_HS_CTRL2,EUSB2_SUSPEND_N_SEL,0))!=0)return r;
	return qcom_snps_eusb2_update(phy,EUSB2_CFG0,EUSB2_CMN_OVERRIDE,0);
}

static int qcom_snps_eusb2_disable_vregs(qcom_snps_eusb2*phy){
	int r;
	for(unsigned i=ARRAY_SIZE(phy->vregs);i--;){
		if(!(phy->enabled_vregs&BIT(i)))continue;
		if((r=regulator_disable(phy->vregs[i]))!=0)return r;
		phy->enabled_vregs&=~BIT(i);
	}
	return 0;
}

static int qcom_snps_eusb2_enable_vregs(qcom_snps_eusb2*phy){
	int r;
	for(unsigned i=0;i<ARRAY_SIZE(phy->vregs);i++){
		if(i==0&&phy->data->legacy)
			if((r=regulator_set_voltage(phy->vregs[i],phy->voltage_min,phy->voltage_max))!=0)
				goto fail;
		if((r=regulator_enable(phy->vregs[i]))!=0)goto fail;
		phy->enabled_vregs|=BIT(i);
	}
	return 0;
fail:
	return qcom_snps_eusb2_disable_vregs(phy)?:r;
}

static void qcom_snps_eusb2_update_eud(qcom_snps_eusb2*phy,bool set){
	uint32_t value;
	if(!phy->eud_detect)return;
	value=mmio_read32((void*)(uintptr_t)phy->eud_detect->base);
	if(set)value|=BIT(0);
	else value&=~BIT(0);
	mmio_write32((void*)(uintptr_t)phy->eud_detect->base,value);
}

int qcom_snps_eusb2_power(qcom_snps_eusb2*phy,bool on){
	int r;
	if(unlikely(!phy))return EINVAL;
	if(!on){
		if(phy->data->legacy&&phy->eud_detect){
			qcom_snps_eusb2_update_eud(phy,false);
			mem_barrier();
		}
		return qcom_snps_eusb2_disable_vregs(phy);
	}
	if((r=qcom_snps_eusb2_enable_vregs(phy))!=0)return r;
	if(phy->data->legacy&&phy->eud_detect){
		mem_barrier();
		qcom_snps_eusb2_update_eud(phy,true);
	}
	return 0;
}

int qcom_snps_eusb2_cleanup(qcom_snps_eusb2*phy){
	int r,cleanup=0;
	if(phy->clock_enabled){
		clk_disable_unprepare(phy->ref_clk);
		phy->clock_enabled=false;
	}
	if(phy->source_clock_enabled){
		clk_disable_unprepare(phy->ref_clk_src);
		phy->source_clock_enabled=false;
	}
	if(phy->repeater_initialized){
		if((r=phy_exit_checked(phy->repeater))!=0)return r;
		phy->repeater_initialized=false;
	}
	if((r=qcom_snps_eusb2_power(phy,false))!=0)return r;
	phy->initialized=false;
	return cleanup;
}

int qcom_snps_eusb2_set_mode(phy*lane,phy_mode mode,unsigned submode){
	qcom_snps_eusb2*phy=lane?lane->private:NULL;
	bool valid_mode;
	if(unlikely(!phy))return EINVAL;
	valid_mode=(mode>=PHY_MODE_USB_HOST&&mode<=PHY_MODE_USB_HOST_SS)||
		(mode>=PHY_MODE_USB_DEVICE&&mode<=PHY_MODE_USB_DEVICE_SS)||mode==PHY_MODE_USB_OTG;
	if(!valid_mode)return ENOTSUP;
	if(phy->repeater){
		int r=phy_set_mode(phy->repeater,mode,submode);
		if(r)return r;
	}
	phy->mode=mode;
	return 0;
}

int qcom_snps_eusb2_init(phy*lane){
	qcom_snps_eusb2*phy=lane?lane->private:NULL;
	int cleanup,r;
	if(unlikely(!phy))return EINVAL;
	if(phy->initialized)return 0;
	if(phy->eud_enable&&(mmio_read32((void*)(uintptr_t)phy->eud_enable->base)&BIT(0)))
		return EBUSY;
	if((r=qcom_snps_eusb2_power(phy,true))!=0)goto fail;
	if(phy->repeater){
		r=phy_init(phy->repeater);
		phy->repeater_initialized=!r||phy_cleanup_pending(phy->repeater,PHY_CLEANUP_INIT);
		if(r)goto fail;
		if(phy->mode!=PHY_MODE_INVALID&&(r=phy_set_mode(phy->repeater,phy->mode,0))!=0)goto fail;
	}
	if(phy->ref_clk_src){
		if((r=clk_prepare_enable(phy->ref_clk_src))!=0)goto fail;
		phy->source_clock_enabled=true;
	}
	if(phy->ref_clk){
		if((r=clk_prepare_enable(phy->ref_clk))!=0)goto fail;
		phy->clock_enabled=true;
	}
	if((r=reset_control_assert(phy->reset))!=0)goto fail;
	usleep(150);
	if((r=reset_control_deassert(phy->reset))!=0)goto fail;
	if((r=qcom_snps_eusb2_hw_init(phy))!=0)goto fail;
	phy->initialized=true;
	return 0;
fail:
	cleanup=qcom_snps_eusb2_cleanup(phy);
	if(cleanup){
		dev_warn(phy->dev,"eUSB2 init failed %d; cleanup failed %d",r,cleanup);
		(void)phy_mark_cleanup_pending(lane,PHY_CLEANUP_INIT);
		return cleanup;
	}
	return r;
}

int qcom_snps_eusb2_exit(phy*lane){
	qcom_snps_eusb2*phy=lane?lane->private:NULL;
	return phy?qcom_snps_eusb2_cleanup(phy):EINVAL;
}

static const phy_ops qcom_snps_eusb2_ops={
	.init=qcom_snps_eusb2_init,
	.exit_checked=qcom_snps_eusb2_exit,
	.set_mode=qcom_snps_eusb2_set_mode,
};

static int qcom_snps_eusb2_put_resources(qcom_snps_eusb2*phy){
	int r;
	if(phy->initialized||phy->repeater_initialized||phy->clock_enabled||
		phy->source_clock_enabled||phy->enabled_vregs)
		return EBUSY;
	if(phy->repeater&&(r=phy_put_checked(phy->repeater))!=0)return r;
	phy->repeater=NULL;
	for(unsigned i=0;i<ARRAY_SIZE(phy->vregs);i++){
		if(phy->vregs[i]&&(r=regulator_put_checked(phy->vregs[i]))!=0)return r;
		phy->vregs[i]=NULL;
	}
	reset_control_put(phy->reset),phy->reset=NULL;
	clk_put(phy->ref_clk),phy->ref_clk=NULL;
	clk_put(phy->ref_clk_src),phy->ref_clk_src=NULL;
	return 0;
}

static device_mem*qcom_snps_eusb2_named_resource(device*dev,const char*name){
	fdt tree=of_node_get_fdt(&dev->of);
	device_mem*resource=dev->res;
	int index;
	if(!tree||!name)return NULL;
	index=fdt_stringlist_search(tree,dev->of.node,"reg-names",name);
	if(index<0)return NULL;
	while(resource&&index--)resource=resource->next;
	return resource;
}

static bool qcom_snps_eusb2_mmio_valid(const device_mem*resource,size_t length){
	return resource&&resource->base&&resource->length>=length;
}

static bool qcom_snps_eusb2_has(device*dev,const char*property){
	fdt tree=of_node_get_fdt(&dev->of);
	int length;
	if(unlikely(!tree||dev->of.node<0||!property))return false;
	return fdt_getprop(tree,dev->of.node,property,&length)!=NULL;
}

int qcom_snps_eusb2_get_repeater(qcom_snps_eusb2*phy){
	struct phy*repeater;
	if(unlikely(!phy||!phy->dev))return EINVAL;
	if(qcom_snps_eusb2_has(phy->dev,"phys")){
		errno=0;
		if(!(repeater=phy_get_optional(phy->dev,NULL)))
			return errno?:EPROBE_DEFER;
		phy->repeater=repeater;
		return 0;
	}
	/* Vendor trees name the same child with a fixed-argument property. */
	if(!qcom_snps_eusb2_has(phy->dev,"usb-repeater"))return 0;
	errno=0;
	if(!(repeater=phy_get_fixed(phy->dev,"usb-repeater",0,0)))
		return errno?:EPROBE_DEFER;
	phy->repeater=repeater;
	return 0;
}

static int qcom_snps_eusb2_probe(device*dev){
	qcom_snps_eusb2*phy;
	const qcom_snps_eusb2_variant*data;
	device_mem*resource;
	uint32_t levels[3];
	int r;
	if(unlikely(!dev||!(phy=dev->data)||!(data=dev->of.match->data)))
		return EINVAL;
	phy->dev=dev;
	phy->data=data;
	resource=data->legacy?qcom_snps_eusb2_named_resource(dev,"eusb2_phy_base"):dev->res;
	if(unlikely(!resource||(!data->legacy&&resource->next)||
		!qcom_snps_eusb2_mmio_valid(resource,EUSB2_LAST_REGISTER+sizeof(uint32_t))||
		resource->length>SIZE_MAX))
		return EINVAL;
	phy->base=(uint8_t*)(uintptr_t)resource->base;
	phy->length=(size_t)resource->length;
	if(data->legacy){
		phy->eud_enable=qcom_snps_eusb2_named_resource(dev,"eud_enable_reg");
		phy->eud_detect=qcom_snps_eusb2_named_resource(dev,"eud_detect_reg");
		if(!qcom_snps_eusb2_mmio_valid(phy->eud_detect,sizeof(uint32_t)))return EINVAL;
		if(phy->eud_enable&&!qcom_snps_eusb2_mmio_valid(phy->eud_enable,sizeof(uint32_t)))
			return EINVAL;
		if(of_read_u32_index(&dev->of,"qcom,vdd-voltage-level",0,&levels[0])!=0||
			of_read_u32_index(&dev->of,"qcom,vdd-voltage-level",1,&levels[1])!=0||
			of_read_u32_index(&dev->of,"qcom,vdd-voltage-level",2,&levels[2])!=0||
			levels[1]>levels[2]||levels[2]>INT_MAX)return EINVAL;
		phy->voltage_min=(int)levels[1];
		phy->voltage_max=(int)levels[2];
	}
	if(!(phy->reset=reset_control_get(dev,data->legacy?"phy_reset":NULL))){r=errno?:EPROBE_DEFER;goto fail;}
	if(data->legacy){
		if(!(phy->ref_clk_src=clk_get(dev,"ref_clk_src"))){r=errno?:EPROBE_DEFER;goto fail;}
		phy->ref_clk=clk_get_optional(dev,"ref_clk");
		if(!phy->ref_clk&&errno){r=errno;goto fail;}
	}else if(!(phy->ref_clk=clk_get(dev,"ref"))){r=errno?:EPROBE_DEFER;goto fail;}
	for(unsigned i=0;i<ARRAY_SIZE(phy->vregs);i++)
		if(!(phy->vregs[i]=regulator_get(dev,qcom_snps_eusb2_supplies[i]))){r=errno?:EPROBE_DEFER;goto fail;}
	if((r=qcom_snps_eusb2_get_repeater(phy))!=0)goto fail;
	phy->lane=(struct phy){.dev=dev,.ops=&qcom_snps_eusb2_ops,.private=phy};
	phy->lanes[0]=&phy->lane;
	phy->provider=(phy_provider){.dev=dev,.phys=phy->lanes,.count=1,.cells=0};
	if((r=phy_provider_register(&phy->provider))!=0)goto fail;
	dev_info(dev,"Qualcomm Synopsys eUSB2 PHY registered");
	return 0;
fail:
	(void)qcom_snps_eusb2_put_resources(phy);
	return r;
}

static int qcom_snps_eusb2_remove(device*dev){
	qcom_snps_eusb2*phy=dev?dev->data:NULL;
	int r;
	if(!phy)return EINVAL;
	if(phy->provider.registered){
		if(!phy->lane.get_count&&!phy->lane.power_count&&
			(phy->lane.init_count||phy_cleanup_pending(&phy->lane,PHY_CLEANUP_INIT))){
			if((r=phy_exit_checked(&phy->lane))!=0)return r;
		}
		if((r=phy_provider_unregister(&phy->provider))!=0)return r;
	}
	return qcom_snps_eusb2_put_resources(phy);
}

static const of_match qcom_snps_eusb2_of_match[]={
	{"qcom,sm8650-snps-eusb2-phy",(void*)&qcom_snps_eusb2_v1},
	{"qcom,sm8550-snps-eusb2-phy",(void*)&qcom_snps_eusb2_v1},
	{"qcom,usb-snps-eusb2-phy",(void*)&qcom_snps_eusb2_legacy},
	{NULL,NULL},
};

static driver qcom_snps_eusb2_driver={
	.id="qcom-snps-eusb2",
	.name="Qualcomm Synopsys eUSB2 PHY",
	.type=DRIVER_GENERIC,
	.data_size=sizeof(qcom_snps_eusb2),
	.probe=qcom_snps_eusb2_probe,
	.remove=qcom_snps_eusb2_remove,
	.of=(of_match*)qcom_snps_eusb2_of_match,
	.features={
		.mmio=true,
		.translatable=true,
	},
};

REGISTER_DRIVER(qcom_snps_eusb2_driver);
