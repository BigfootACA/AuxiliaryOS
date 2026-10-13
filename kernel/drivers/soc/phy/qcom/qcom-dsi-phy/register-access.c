/* SPDX-License-Identifier: LGPL-3.0-or-later */
#include"qcom-dsi-phy.h"

int dsi_phy_wait(uint8_t*base,unsigned offset,uint32_t mask,bool asserted,unsigned timeout_us){
	while(timeout_us){
		bool state=(mmio_read32(base+offset)&mask)!=0;
		if(state==asserted)return 0;
		usleep(MIN(timeout_us,5U));
		timeout_us-=MIN(timeout_us,5U);
	}
	return ETIMEDOUT;
}
