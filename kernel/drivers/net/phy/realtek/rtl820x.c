/*
 * Copyright (C) 2026 BigfootACA <bigfoot@classfun.cn>
 * SPDX-License-Identifier: LGPL-3.0-or-later
 */
#include"realtek-phy.h"

RTL_DRIVER(rtl8201cp,"RTL8201CP Ethernet",0x00008201U,RTL_FAST_FEATURES,NULL,NULL,NULL);
REGISTER_PHY_DRIVER(rtl8201cp,realtek_phy_prepare);

RTL_DRIVER(rtl8201f,"RTL8201F Fast Ethernet",0x001cc816U,RTL_FAST_FEATURES,NULL,NULL,NULL);
REGISTER_PHY_DRIVER(rtl8201f,realtek_phy_prepare);

static phy_driver rtl8208={
	.name="RTL8208 Fast Ethernet",
	.phy_id=0x001cc880U,
	.phy_id_mask=0xfffffff0U,
	.features=RTL_FAST_FEATURES,
};
REGISTER_PHY_DRIVER(rtl8208,realtek_phy_prepare);
