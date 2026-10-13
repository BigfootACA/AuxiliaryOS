/* SPDX-License-Identifier: GPL-2.0 */
#ifndef _KERNEL_DRIVERS_SOC_CLOCK_ROCKCHIP_RK3588_RESET_DATA_H
#define _KERNEL_DRIVERS_SOC_CLOCK_ROCKCHIP_RK3588_RESET_DATA_H

#include<defines.h>
#include<stdint.h>

#define RK3588_RESET_COUNT 661

extern int rk3588_main_cru_reset_offset(uint32_t id,uint32_t*offset);
extern int rk3588_peripheral_pmu_secure_reset_offset(uint32_t id,uint32_t*offset);
extern int rk3588_reset_offset(uint32_t id,uint32_t*offset);

#endif
