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

#endif
