/*
 * Copyright (C) 2026 BigfootACA <bigfoot@classfun.cn>
 * SPDX-License-Identifier: LGPL-3.0-or-later
 */
#include"realtek-phy.h"

RTL_DRIVER(rtl8221b,"RTL8226B/RTL8221B 2.5Gbps PHY",0x001cc840U,RTL_2500_FEATURES,rtl822x_config_init,NULL,rtl_read_status);
REGISTER_PHY_DRIVER(rtl8221b,realtek_phy_prepare);

RTL_DRIVER(rtl8226cg,"RTL8226-CG 2.5Gbps PHY",0x001cc838U,RTL_2500_FEATURES,rtl822x_config_init,NULL,rtl_read_status);
REGISTER_PHY_DRIVER(rtl8226cg,realtek_phy_prepare);

RTL_DRIVER(rtl8226bcg,"RTL8226B-CG/RTL8221B-CG 2.5Gbps PHY",0x001cc848U,RTL_2500_FEATURES,rtl822x_config_init,NULL,rtl_read_status);
REGISTER_PHY_DRIVER(rtl8226bcg,realtek_phy_prepare);

RTL_DRIVER(rtl8221bvbcg,"RTL8221B-VB-CG 2.5Gbps PHY",0x001cc849U,RTL_2500_FEATURES,rtl822x_config_init,NULL,rtl_read_status);
REGISTER_PHY_DRIVER(rtl8221bvbcg,realtek_phy_prepare);

RTL_DRIVER(rtl8221bvmcg,"RTL8221B-VM-CG 2.5Gbps PHY",0x001cc84aU,RTL_2500_FEATURES,rtl822x_config_init,NULL,rtl_read_status);
REGISTER_PHY_DRIVER(rtl8221bvmcg,realtek_phy_prepare);

RTL_DRIVER(rtl8251b,"RTL8251B 5Gbps PHY",0x001cc862U,RTL_5000_FEATURES,rtl822x_config_init,NULL,rtl_read_status);
REGISTER_PHY_DRIVER(rtl8251b,realtek_phy_prepare);

RTL_DRIVER(rtl8224,"RTL8224 2.5Gbps PHY",0x001ccad0U,RTL_2500_FEATURES,NULL,NULL,rtl_read_status);
REGISTER_PHY_DRIVER(rtl8224,realtek_phy_prepare);

RTL_DRIVER(rtl_dummy_sfp,"Realtek SFP PHY mode",0x001ccbffU,RTL_NBASE_FEATURES,NULL,NULL,rtl_read_status);
REGISTER_PHY_DRIVER(rtl_dummy_sfp,realtek_phy_prepare);
