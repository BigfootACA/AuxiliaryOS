/*
 * Copyright (C) 2026 BigfootACA <bigfoot@classfun.cn>
 * SPDX-License-Identifier: LGPL-3.0-or-later
 */

#ifndef _KERNEL_DRIVERS_NET_PHY_REALTEK_PHY_H
#define _KERNEL_DRIVERS_NET_PHY_REALTEK_PHY_H

#include<defines.h>
#include<stdbool.h>
#include<stdint.h>
#include<kernel/net/phy.h>

#define RTL_GENERIC_PHYID 0x001cc800U
#define RTL_8211FVD_PHYID 0x001cc878U

#define RTL_FAST_FEATURES  (PHY_FEATURE_10|PHY_FEATURE_100)
#define RTL_GBIT_FEATURES  PHY_FEATURE_GBIT
#define RTL_2500_FEATURES  (PHY_FEATURE_GBIT|PHY_FEATURE_2500)
#define RTL_5000_FEATURES  (PHY_FEATURE_GBIT|PHY_FEATURE_2500|PHY_FEATURE_5000)
#define RTL_NBASE_FEATURES (PHY_FEATURE_GBIT|PHY_FEATURE_2500|PHY_FEATURE_5000|PHY_FEATURE_10000)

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

extern int rtl_read_status(phy_device*phydev);
extern int rtl_soft_reset(phy_device*phydev);
extern int rtl_config_aneg(phy_device*phydev);
extern int rtl_detect_nbase_features(phy_device*phydev);
extern int rtl_known_nbase_features(phy_device*phydev);
extern int rtl8211_config_aneg(phy_device*phydev);
extern int rtl8211c_config_init(phy_device*phydev);
extern int rtl8211e_config_init(phy_device*phydev);
extern int rtl8211f_config_init(phy_device*phydev);
extern int rtl822x_config_init(phy_device*phydev);
extern int rtl8366rb_config_init(phy_device*phydev);
extern int rtl9000a_config_init(phy_device*phydev);
extern int rtl9000a_read_status(phy_device*phydev);
extern int rtl9000a_config_intr(phy_device*phydev,bool enable);
extern int rtl9000a_handle_interrupt(phy_device*phydev);
extern int rtl8201_phy_config_intr(phy_device*phydev,bool enable);
extern int rtl8201_phy_handle_interrupt(phy_device*phydev);
extern int rtl821x_phy_config_intr(phy_device*phydev,bool enable);
extern int rtl821x_phy_handle_interrupt(phy_device*phydev);
extern int rtl8211f_phy_config_intr(phy_device*phydev,bool enable);
extern int rtl8211f_phy_handle_interrupt(phy_device*phydev);
extern int rtl8221b_phy_config_intr(phy_device*phydev,bool enable);
extern int rtl8221b_phy_handle_interrupt(phy_device*phydev);
extern void realtek_phy_prepare(phy_driver*driver);

#endif
