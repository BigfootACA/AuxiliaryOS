// SPDX-License-Identifier: GPL-2.0
/* Qualcomm ULPI USB HS PHY, adapted from Linux mainline. */

#define TAG "qcom-usb-hs-phy"
#include<defines.h>
#include<errno.h>
#include<limits.h>
#include<stdint.h>
#include<stddef.h>
#include<stdbool.h>
#include<stdlib.h>
#include<string.h>
#include<libfdt.h>
#include<kernel/core/fdt.h>
#include<kernel/core/of.h>
#include<kernel/core/log.h>
#include<kernel/core/kernel.h>
#include<kernel/core/sections.h>
#include<kernel/core/initdata.h>
#include<kernel/core/driver.h>
#include<kernel/soc/clock.h>
#include<kernel/soc/phy.h>
#include<kernel/soc/reset.h>
#include<kernel/power/regulator.h>
#include<kernel/usb/ulpi.h>
#include<platform.h>
#include"qcom-usb-hs.h"

static bool qcom_usb_hs_host(phy_mode mode){
	switch(mode){
		case PHY_MODE_USB_HOST:
		case PHY_MODE_USB_HOST_LS:
		case PHY_MODE_USB_HOST_FS:
		case PHY_MODE_USB_HOST_HS:
		case PHY_MODE_USB_HOST_SS:
			return true;
		default:
			return false;
	}
}

static bool qcom_usb_hs_device(phy_mode mode){
	switch(mode){
		case PHY_MODE_USB_DEVICE:
		case PHY_MODE_USB_DEVICE_LS:
		case PHY_MODE_USB_DEVICE_FS:
		case PHY_MODE_USB_DEVICE_HS:
		case PHY_MODE_USB_DEVICE_SS:
			return true;
		default:
			return false;
	}
}

/*
 * The PHY takes VBUS-valid from an external pin, which the charger reports
 * through an extcon on boards that wire it. Nothing in this kernel provides
 * that extcon yet, so while the device role is selected assume the board is
 * attached: without VBUSVLDEXT the PHY stays untethered and the controller
 * never drives D+. Host mode clears both bits again.
 */
static int qcom_usb_hs_external_vbus(qcom_usb_hs_phy*phy,bool enabled){
	int r;
	if((r=ulpi_write(phy->ulpi,
		QCOM_USB_HS_ULPI_SET(QCOM_USB_HS_ULPI_PWR_CLK_MNG_REG),
		QCOM_USB_HS_ULPI_PWR_OTG_COMP_DISABLE)))return r;
	if(enabled&&!phy->vbus_assumed)
		dev_info(phy->dev,"no VBUS extcon provider, assuming VBUS is present");
	phy->vbus_assumed=enabled;
	return ulpi_write(phy->ulpi,
		enabled?QCOM_USB_HS_ULPI_SET(QCOM_USB_HS_ULPI_MISC_A):
		QCOM_USB_HS_ULPI_CLR(QCOM_USB_HS_ULPI_MISC_A),
		QCOM_USB_HS_ULPI_MISC_A_VBUSVLDEXTSEL|
		QCOM_USB_HS_ULPI_MISC_A_VBUSVLDEXT);
}

int qcom_usb_hs_set_mode(phy*lane,phy_mode mode,unsigned submode){
	qcom_usb_hs_phy*phy=lane?lane->private:NULL;
	bool host,device;
	uint8_t value=0;
	int r;
	(void)submode;
	if(unlikely(!phy||!phy->ulpi))RET(EINVAL);
	host=qcom_usb_hs_host(mode);
	device=qcom_usb_hs_device(mode);
	if(mode==PHY_MODE_USB_OTG){
		host=device=true;
	}else if(!host&&!device)RET(EINVAL);
	if(phy->external_vbus){
		r=qcom_usb_hs_external_vbus(phy,device);
		if(r)return r;
	}else{
		if(host)value|=QCOM_USB_HS_ULPI_INT_IDGRD;
		if(device)value|=QCOM_USB_HS_ULPI_INT_SESS_VALID;
		if((r=ulpi_write(phy->ulpi,QCOM_USB_HS_ULPI_USB_INT_EN_RISE,value)))return r;
		if((r=ulpi_write(phy->ulpi,QCOM_USB_HS_ULPI_USB_INT_EN_FALL,value)))return r;
	}
	phy->mode=mode;
	phy->mode_valid=true;
	return 0;
}

int qcom_usb_hs_parse_init_seq(device*dev,qcom_usb_hs_phy*phy){
	qcom_usb_hs_seq*sequence=NULL;
	int count,r;
	if(unlikely(!dev||!phy))RET(EINVAL);
	count=of_count_u8(&dev->of,"qcom,init-seq");
	if(count==-FDT_ERR_NOTFOUND)count=0;
	else if(count<0)return -count;
	if(count%2)RET(EINVAL);
	if(count){
		size_t entries=(size_t)count/2U;
		if(entries>SIZE_MAX/sizeof(*sequence))RET(EOVERFLOW);
		sequence=zalloc(entries*sizeof(*sequence));
		if(!sequence)RET(ENOMEM);
		for(size_t i=0;i<entries;i++){
			uint8_t address,value;
			if((r=of_read_u8_index(&dev->of,"qcom,init-seq",(int)(i*2U),&address))!=0||
			   (r=of_read_u8_index(&dev->of,"qcom,init-seq",(int)(i*2U+1U),&value))!=0){
				free(sequence);
				return -r;
			}
			sequence[i]=(qcom_usb_hs_seq){.address=address,.value=value};
		}
	}
	free(phy->init_seq);
	phy->init_seq=sequence;
	phy->init_seq_count=(unsigned)(count/2);
	return 0;
}

static reset_control*qcom_usb_hs_get_reset(
	device*dev,const char*name,unsigned index,bool optional
){
	reset_control*control=reset_control_get(dev,name);
	if(!control&&(errno==ENOENT||errno==ENODEV)){
		errno=0;
		control=reset_control_get_index(dev,index);
	}
	if(control)return control;
	if(optional&&(errno==ENOENT||errno==ENODEV||errno==ERANGE)){
		errno=0;
		return NULL;
	}
	return NULL;
}

int qcom_usb_hs_get_resets(device*dev,qcom_usb_hs_phy*phy){
	reset_control*phy_reset,*por_reset;
	if(unlikely(!dev||!phy))RET(EINVAL);
	phy_reset=qcom_usb_hs_get_reset(dev,"phy",0,false);
	if(!phy_reset)return errno?:ENOENT;
	por_reset=qcom_usb_hs_get_reset(dev,"por",1,true);
	if(!por_reset&&errno){
		reset_control_put(phy_reset);
		return errno;
	}
	phy->phy_reset=phy_reset;
	phy->por_reset=por_reset;
	return 0;
}

static void qcom_usb_hs_disable_regulators(qcom_usb_hs_phy*phy){
	if(phy->v3p3_enabled){
		(void)regulator_disable(phy->v3p3);
		phy->v3p3_enabled=false;
	}
	if(phy->v1p8_enabled){
		(void)regulator_disable(phy->v1p8);
		phy->v1p8_enabled=false;
	}
}

static void qcom_usb_hs_disable_clocks(qcom_usb_hs_phy*phy){
	if(phy->sleep_enabled){
		clk_disable_unprepare(phy->sleep_clk);
		phy->sleep_enabled=false;
	}
	if(phy->ref_enabled){
		clk_disable_unprepare(phy->ref_clk);
		phy->ref_enabled=false;
	}
}

int qcom_usb_hs_power_on(phy*lane){
	qcom_usb_hs_phy*phy=lane?lane->private:NULL;
	int r;
	if(unlikely(!phy||!phy->ulpi||!phy->v1p8||!phy->v3p3))RET(EINVAL);
	if(lane->power_count)RET(EALREADY);
	if((r=clk_prepare_enable(phy->ref_clk)))return r;
	phy->ref_enabled=true;
	if((r=clk_prepare_enable(phy->sleep_clk)))goto fail;
	phy->sleep_enabled=true;
	if((r=regulator_set_load(phy->v1p8,50000))&&r!=ENOTSUP)goto fail;
	if((r=regulator_enable(phy->v1p8)))goto fail;
	phy->v1p8_enabled=true;
	if((r=regulator_set_voltage(phy->v3p3,3050000,3300000)))goto fail;
	if((r=regulator_set_load(phy->v3p3,50000))&&r!=ENOTSUP)goto fail;
	if((r=regulator_enable(phy->v3p3)))goto fail;
	phy->v3p3_enabled=true;
	for(unsigned i=0;i<phy->init_seq_count;i++){
		qcom_usb_hs_seq*entry=&phy->init_seq[i];
		if((r=ulpi_write(phy->ulpi,
			QCOM_USB_HS_ULPI_EXT_VENDOR_SPECIFIC+entry->address,
			entry->value)))goto fail;
	}
	/*
	 * Linux pulses the PHY block reset here, after the ULPI vendor
	 * registers are written, and leaves the controller POR alone.
	 */
	if(phy->phy_reset&&(r=reset_control_reset(phy->phy_reset)))goto fail;
	if(phy->por_reset&&(r=reset_control_reset(phy->por_reset)))goto fail;
	if(phy->mode_valid&&(r=qcom_usb_hs_set_mode(lane,phy->mode,0)))goto fail;
	return 0;
fail:
	qcom_usb_hs_disable_regulators(phy);
	qcom_usb_hs_disable_clocks(phy);
	return r;
}

void qcom_usb_hs_power_off(phy*lane){
	qcom_usb_hs_phy*phy=lane?lane->private:NULL;
	if(!phy)return;
	qcom_usb_hs_disable_regulators(phy);
	qcom_usb_hs_disable_clocks(phy);
}

static const phy_ops qcom_usb_hs_ops={
	.power_on=qcom_usb_hs_power_on,
	.power_off=qcom_usb_hs_power_off,
	.set_mode=qcom_usb_hs_set_mode,
};

static void qcom_usb_hs_put_resources(qcom_usb_hs_phy*phy){
	if(!phy)return;
	if(phy->provider_registered){
		(void)phy_provider_unregister(&phy->provider);
		phy->provider_registered=false;
	}
	reset_control_put(phy->por_reset);
	phy->por_reset=NULL;
	reset_control_put(phy->phy_reset);
	phy->phy_reset=NULL;
	regulator_put(phy->v3p3);
	phy->v3p3=NULL;
	regulator_put(phy->v1p8);
	phy->v1p8=NULL;
	clk_put(phy->sleep_clk);
	phy->sleep_clk=NULL;
	clk_put(phy->ref_clk);
	phy->ref_clk=NULL;
	ulpi_put(phy->ulpi);
	phy->ulpi=NULL;
	free(phy->init_seq);
	phy->init_seq=NULL;
	phy->init_seq_count=0;
}

static int qcom_usb_hs_probe(device*dev){
	qcom_usb_hs_phy*phy;
	fdt tree;
	int length,r;
	if(unlikely(!dev||!(phy=dev->data)))RET(EINVAL);
	memzero(phy,sizeof(*phy));
	phy->dev=dev;
	if((r=qcom_usb_hs_parse_init_seq(dev,phy)))goto fail;
	if(!(phy->ulpi=ulpi_get(dev))){
		r=errno?:EPROBE_DEFER;
		dev_warn(dev,"no ULPI transport yet, deferring: %s",strerror(r));
		goto fail;
	}
	if(!(phy->ref_clk=clk_get(dev,"ref"))){
		r=errno?:EPROBE_DEFER;
		dev_warn(dev,"no ref clock yet, deferring: %s",strerror(r));
		goto fail;
	}
	if(!(phy->sleep_clk=clk_get(dev,"sleep"))){
		r=errno?:EPROBE_DEFER;
		dev_warn(dev,"no sleep clock yet, deferring: %s",strerror(r));
		goto fail;
	}
	if(!(phy->v1p8=regulator_get(dev,"v1p8"))){
		r=errno?:EPROBE_DEFER;
		dev_warn(dev,"no v1p8 supply yet, deferring: %s",strerror(r));
		goto fail;
	}
	if(!(phy->v3p3=regulator_get(dev,"v3p3"))){
		r=errno?:EPROBE_DEFER;
		dev_warn(dev,"no v3p3 supply yet, deferring: %s",strerror(r));
		goto fail;
	}
	if((r=qcom_usb_hs_get_resets(dev,phy))){
		dev_warn(dev,"no PHY resets yet, deferring: %s",strerror(r));
		goto fail;
	}
	tree=of_node_get_fdt(&dev->of);
	if(tree&&fdt_getprop(tree,dev->of.node,"extcon",&length))phy->external_vbus=true;
	phy->lane=(struct phy){
		.dev=dev,
		.ops=&qcom_usb_hs_ops,
		.private=phy,
		.of_node=dev->of.node,
		.of_node_valid=tree!=NULL,
	};
	phy->lanes[0]=&phy->lane;
	phy->provider=(phy_provider){
		.dev=dev,
		.phys=phy->lanes,
		.count=1,
		.cells=0,
	};
	if((r=phy_provider_register(&phy->provider)))goto fail;
	phy->provider_registered=true;
	dev_info(dev,"Qualcomm USB HS ULPI PHY registered");
	return 0;
fail:
	qcom_usb_hs_put_resources(phy);
	return r;
}

static int qcom_usb_hs_remove(device*dev){
	qcom_usb_hs_phy*phy;
	int r;
	if(unlikely(!dev||!(phy=dev->data)))RET(EINVAL);
	if(phy->provider_registered){
		if((r=phy_provider_unregister(&phy->provider)))return r;
		phy->provider_registered=false;
	}
	qcom_usb_hs_put_resources(phy);
	memzero(phy,sizeof(*phy));
	return 0;
}

static const of_match qcom_usb_hs_of_match[]={
	{"qcom,usb-hs-phy-msm8916",NULL},
	{"qcom,usb-hs-phy",NULL},
	{NULL,NULL},
};

static driver qcom_usb_hs_driver={
	.id="qcom-usb-hs-phy",
	.name="Qualcomm USB HS ULPI PHY",
	.type=DRIVER_GENERIC,
	.data_size=sizeof(qcom_usb_hs_phy),
	.probe=qcom_usb_hs_probe,
	.remove=qcom_usb_hs_remove,
	.of=(of_match*)qcom_usb_hs_of_match,
};

REGISTER_DRIVER(qcom_usb_hs_driver);
