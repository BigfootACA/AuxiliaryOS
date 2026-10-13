/*
 * Copyright (C) 2026 BigfootACA <bigfoot@classfun.cn>
 * SPDX-License-Identifier: LGPL-3.0-or-later
 */

#ifndef _KERNEL_DRIVERS_NET_PHY_CORE_PHYLIB_H
#define _KERNEL_DRIVERS_NET_PHY_CORE_PHYLIB_H

#include<defines.h>
#include<stdbool.h>
#include<kernel/net/phy.h>

extern void phy_driver_put(phy_driver*driver);
extern int phy_read_status(phy_device*phydev);
extern void phy_adjust(phy_device*phydev);
extern bool phy_interrupt(unsigned irq,void*arg);
extern int phy_state_machine(void*arg);

#endif
