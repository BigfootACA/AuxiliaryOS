/*
 * Copyright (C) 2026 BigfootACA <bigfoot@classfun.cn>
 * SPDX-License-Identifier: LGPL-3.0-or-later
 */
#include"realtek-phy.h"

RTL_DRIVER(rtl9000a,"RTL9000AA/RTL9000AN Ethernet",0x001ccb00U,PHY_FEATURE_100,rtl9000a_config_init,NULL,rtl9000a_read_status);
REGISTER_PHY_DRIVER(rtl9000a,realtek_phy_prepare);
