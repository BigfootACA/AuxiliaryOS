/*
 * Copyright (C) 2026 BigfootACA <bigfoot@classfun.cn>
 * SPDX-License-Identifier: LGPL-3.0-or-later
 */
#include"realtek-phy.h"

RTL_DRIVER(rtl8366rb,"RTL8366RB Gigabit Ethernet",0x001cc961U,RTL_GBIT_FEATURES,rtl8366rb_config_init,NULL,NULL);
REGISTER_PHY_DRIVER(rtl8366rb,realtek_phy_prepare);

RTL_DRIVER(rtl8365mb,"RTL8365MB-VC Gigabit Ethernet",0x001cc942U,RTL_GBIT_FEATURES,NULL,NULL,NULL);
REGISTER_PHY_DRIVER(rtl8365mb,realtek_phy_prepare);

RTL_DRIVER(rtl8366s,"RTL8366S Gigabit Ethernet",0x001cc960U,RTL_GBIT_FEATURES,NULL,NULL,NULL);
REGISTER_PHY_DRIVER(rtl8366s,realtek_phy_prepare);
