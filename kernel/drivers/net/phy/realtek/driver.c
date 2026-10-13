/*
 * Copyright (C) 2026 BigfootACA <bigfoot@classfun.cn>
 * SPDX-License-Identifier: LGPL-3.0-or-later
 */

#define TAG "realtek-phy"
#include<defines.h>
#include<assert.h>
#include<errno.h>
#include<stdbool.h>
#include<stdint.h>
#include<kernel/core/log.h>
#include"realtek-phy.h"
#include<kernel/core/sections.h>
#include<kernel/core/initdata.h>

#define RTL_FAST_FEATURES  (PHY_FEATURE_10|PHY_FEATURE_100)
#define RTL_GBIT_FEATURES  PHY_FEATURE_GBIT
#define RTL_2500_FEATURES  (PHY_FEATURE_GBIT|PHY_FEATURE_2500)
#define RTL_5000_FEATURES  (PHY_FEATURE_GBIT|PHY_FEATURE_2500|PHY_FEATURE_5000)
#define RTL_NBASE_FEATURES (PHY_FEATURE_GBIT|PHY_FEATURE_2500|PHY_FEATURE_5000|PHY_FEATURE_10000)

static bool rtl_vendor_match(phy_device*phydev){
	return phydev&&(phydev->phy_id&0xfffffc00U)==RTL_GENERIC_PHYID;
}

static phy_driver rtl_generic_driver={
	.name="Generic FE/GE Realtek PHY",
	.match=rtl_vendor_match,
	.features=RTL_NBASE_FEATURES,
	.probe=rtl_detect_nbase_features,
	.soft_reset=rtl_soft_reset,
	.config_aneg=rtl_config_aneg,
	.read_status=rtl_read_status,
	.suspend=genphy_suspend,
	.resume=genphy_resume,
};

#define RTL_DRIVER(_var,_name,_id,_features,_init,_aneg,_status) \
	static phy_driver _var={ \
		.name=_name, \
		.phy_id=_id, \
		.phy_id_mask=UINT32_MAX, \
		.features=_features, \
		.soft_reset=rtl_soft_reset, \
		.config_init=_init, \
		.config_aneg=_aneg, \
		.read_status=_status, \
		.suspend=genphy_suspend, \
		.resume=genphy_resume, \
	}

RTL_DRIVER(rtl8201cp,"RTL8201CP Ethernet",0x00008201U,RTL_FAST_FEATURES,NULL,NULL,NULL);
RTL_DRIVER(rtl8201f,"RTL8201F Fast Ethernet",0x001cc816U,RTL_FAST_FEATURES,NULL,NULL,NULL);

static phy_driver rtl8208={
	.name="RTL8208 Fast Ethernet",
	.phy_id=0x001cc880U,
	.phy_id_mask=0xfffffff0U,
	.features=RTL_FAST_FEATURES,
};

RTL_DRIVER(rtl8211,"RTL8211 Gigabit Ethernet",0x001cc910U,RTL_GBIT_FEATURES,NULL,rtl8211_config_aneg,NULL);
RTL_DRIVER(rtl8211b,"RTL8211B Gigabit Ethernet",0x001cc912U,RTL_GBIT_FEATURES,NULL,NULL,NULL);
RTL_DRIVER(rtl8211c,"RTL8211C Gigabit Ethernet",0x001cc913U,RTL_GBIT_FEATURES,rtl8211c_config_init,NULL,NULL);
RTL_DRIVER(rtl8211dn,"RTL8211DN Gigabit Ethernet",0x001cc914U,RTL_GBIT_FEATURES,NULL,NULL,NULL);
RTL_DRIVER(rtl8211e,"RTL8211E Gigabit Ethernet",0x001cc915U,RTL_GBIT_FEATURES,rtl8211e_config_init,NULL,NULL);
RTL_DRIVER(rtl8211f,"RTL8211F Gigabit Ethernet",0x001cc916U,RTL_GBIT_FEATURES,rtl8211f_config_init,NULL,rtl_read_status);
RTL_DRIVER(rtl8211fvd,"RTL8211F-VD Gigabit Ethernet",RTL_8211FVD_PHYID,RTL_GBIT_FEATURES,rtl8211f_config_init,NULL,rtl_read_status);
RTL_DRIVER(rtl8221b,"RTL8226B/RTL8221B 2.5Gbps PHY",0x001cc840U,RTL_2500_FEATURES,rtl822x_config_init,NULL,rtl_read_status);
RTL_DRIVER(rtl8226cg,"RTL8226-CG 2.5Gbps PHY",0x001cc838U,RTL_2500_FEATURES,rtl822x_config_init,NULL,rtl_read_status);
RTL_DRIVER(rtl8226bcg,"RTL8226B-CG/RTL8221B-CG 2.5Gbps PHY",0x001cc848U,RTL_2500_FEATURES,rtl822x_config_init,NULL,rtl_read_status);
RTL_DRIVER(rtl8221bvbcg,"RTL8221B-VB-CG 2.5Gbps PHY",0x001cc849U,RTL_2500_FEATURES,rtl822x_config_init,NULL,rtl_read_status);
RTL_DRIVER(rtl8221bvmcg,"RTL8221B-VM-CG 2.5Gbps PHY",0x001cc84aU,RTL_2500_FEATURES,rtl822x_config_init,NULL,rtl_read_status);
RTL_DRIVER(rtl8251b,"RTL8251B 5Gbps PHY",0x001cc862U,RTL_5000_FEATURES,rtl822x_config_init,NULL,rtl_read_status);
RTL_DRIVER(rtl8224,"RTL8224 2.5Gbps PHY",0x001ccad0U,RTL_2500_FEATURES,NULL,NULL,rtl_read_status);
RTL_DRIVER(rtl_dummy_sfp,"Realtek SFP PHY mode",0x001ccbffU,RTL_NBASE_FEATURES,NULL,NULL,rtl_read_status);
RTL_DRIVER(rtl8366rb,"RTL8366RB Gigabit Ethernet",0x001cc961U,RTL_GBIT_FEATURES,rtl8366rb_config_init,NULL,NULL);
RTL_DRIVER(rtl9000a,"RTL9000AA/RTL9000AN Ethernet",0x001ccb00U,PHY_FEATURE_100,rtl9000a_config_init,NULL,rtl9000a_read_status);
RTL_DRIVER(rtl8365mb,"RTL8365MB-VC Gigabit Ethernet",0x001cc942U,RTL_GBIT_FEATURES,NULL,NULL,NULL);
RTL_DRIVER(rtl8366s,"RTL8366S Gigabit Ethernet",0x001cc960U,RTL_GBIT_FEATURES,NULL,NULL,NULL);

static phy_driver*const realtek_drivers[]={
	&rtl8201cp,
	&rtl8201f,
	&rtl8208,
	&rtl8211,
	&rtl8211b,
	&rtl8211c,
	&rtl8211dn,
	&rtl8211e,
	&rtl8211f,
	&rtl8211fvd,
	&rtl8221b,
	&rtl8226cg,
	&rtl8226bcg,
	&rtl8221bvbcg,
	&rtl8221bvmcg,
	&rtl8251b,
	&rtl8224,
	&rtl_dummy_sfp,
	&rtl8366rb,
	&rtl9000a,
	&rtl8365mb,
	&rtl8366s,
};

static void realtek_phy_configure_interrupts(phy_driver*driver){
	switch(driver->phy_id){
		case 0x001cc816U:
			driver->config_intr=rtl8201_phy_config_intr;
			driver->handle_interrupt=rtl8201_phy_handle_interrupt;
			break;
		case 0x001cc912U:
		case 0x001cc914U:
		case 0x001cc915U:
			driver->config_intr=rtl821x_phy_config_intr;
			driver->handle_interrupt=rtl821x_phy_handle_interrupt;
			break;
		case 0x001cc916U:
		case RTL_8211FVD_PHYID:
			driver->config_intr=rtl8211f_phy_config_intr;
			driver->handle_interrupt=rtl8211f_phy_handle_interrupt;
			break;
		case 0x001cc849U:
		case 0x001cc84aU:
			driver->config_intr=rtl8221b_phy_config_intr;
			driver->handle_interrupt=rtl8221b_phy_handle_interrupt;
			break;
		case 0x001ccb00U:
			driver->config_intr=rtl9000a_config_intr;
			driver->handle_interrupt=rtl9000a_handle_interrupt;
			break;
		default:break;
	}
}

static void realtek_phy_register(void){
	int r;
	if((r=phy_driver_register(&rtl_generic_driver))!=0&&r!=EEXIST)log_warn("register generic Realtek PHY failed: %d",r);
	for(unsigned i=0;i<ARRAY_SIZE(realtek_drivers);i++){
		phy_driver*driver=realtek_drivers[i];
		if(!driver->config_aneg)driver->config_aneg=rtl_config_aneg;
		if(driver->features&(PHY_FEATURE_2500|PHY_FEATURE_5000|PHY_FEATURE_10000))driver->probe=rtl_known_nbase_features;
		realtek_phy_configure_interrupts(driver);
		if((r=phy_driver_register(driver))!=0&&r!=EEXIST)log_warn("register %s failed: %d",driver->name,r);
	}
}

KERNEL_CONSTRUCTOR(realtek_phy_register);
