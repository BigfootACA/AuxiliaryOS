/* SPDX-License-Identifier: LGPL-3.0-or-later */
#ifndef KERNEL_DRIVERS_SOC_CLOCK_SUNXI_CCU_CORE_H
#define KERNEL_DRIVERS_SOC_CLOCK_SUNXI_CCU_CORE_H

#include"../ccu.h"
#include<stdlib.h>
#include<kernel/core/kernel.h>

extern const clk_ops ccu_clock_ops;
extern const reset_controller_ops ccu_reset_ops;
extern clk_hw*ccu_parent(sunxi_ccu_data*data,int id);
extern int ccu_clock_enable(clk_hw*hw);

#endif
