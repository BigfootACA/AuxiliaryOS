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

void realtek_phy_prepare(phy_driver*driver){
	if(!driver)return;
	if(!driver->config_aneg)driver->config_aneg=rtl_config_aneg;
	if(driver->features&(PHY_FEATURE_2500|PHY_FEATURE_5000|PHY_FEATURE_10000))
		driver->probe=rtl_known_nbase_features;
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

REGISTER_PHY_DRIVER(rtl_generic_driver,NULL);
