/* SPDX-License-Identifier: GPL-2.0 */
#include<errno.h>

#include "../rockchip.h"
#include "../rk3588-reset-data.h"

int rk3588_reset_offset(uint32_t id,uint32_t*offset){
	int r;
	if(unlikely(!offset))return EINVAL;
	if((r=rk3588_main_cru_reset_offset(id,offset))!=ENOENT)return r;
	r=rk3588_peripheral_pmu_secure_reset_offset(id,offset);
	return r==ENOENT?EINVAL:r;
}
