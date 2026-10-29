/*
 * Copyright (C) 2026 BigfootACA <bigfoot@classfun.cn>
 * SPDX-License-Identifier: LGPL-3.0-or-later
 */
#include"realtek-phy.h"

RTL_DRIVER(rtl8211,"RTL8211 Gigabit Ethernet",0x001cc910U,RTL_GBIT_FEATURES,NULL,rtl8211_config_aneg,NULL);
REGISTER_PHY_DRIVER(rtl8211,realtek_phy_prepare);

RTL_DRIVER(rtl8211b,"RTL8211B Gigabit Ethernet",0x001cc912U,RTL_GBIT_FEATURES,NULL,NULL,NULL);
REGISTER_PHY_DRIVER(rtl8211b,realtek_phy_prepare);

RTL_DRIVER(rtl8211c,"RTL8211C Gigabit Ethernet",0x001cc913U,RTL_GBIT_FEATURES,rtl8211c_config_init,NULL,NULL);
REGISTER_PHY_DRIVER(rtl8211c,realtek_phy_prepare);

RTL_DRIVER(rtl8211dn,"RTL8211DN Gigabit Ethernet",0x001cc914U,RTL_GBIT_FEATURES,NULL,NULL,NULL);
REGISTER_PHY_DRIVER(rtl8211dn,realtek_phy_prepare);

RTL_DRIVER(rtl8211e,"RTL8211E Gigabit Ethernet",0x001cc915U,RTL_GBIT_FEATURES,rtl8211e_config_init,NULL,NULL);
REGISTER_PHY_DRIVER(rtl8211e,realtek_phy_prepare);

RTL_DRIVER(rtl8211f,"RTL8211F Gigabit Ethernet",0x001cc916U,RTL_GBIT_FEATURES,rtl8211f_config_init,NULL,rtl_read_status);
REGISTER_PHY_DRIVER(rtl8211f,realtek_phy_prepare);

RTL_DRIVER(rtl8211fvd,"RTL8211F-VD Gigabit Ethernet",RTL_8211FVD_PHYID,RTL_GBIT_FEATURES,rtl8211f_config_init,NULL,rtl_read_status);
REGISTER_PHY_DRIVER(rtl8211fvd,realtek_phy_prepare);
