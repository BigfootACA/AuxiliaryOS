/* SPDX-License-Identifier: GPL-2.0-only */
/* RK817 charger event handling behind the RK8xx shared parent interrupt. */

#define TAG "rk8xx-charger"
#include "rk8xx-charger.h"

#define RK817_CHRG_STS 0xfa
#define RK817_CHRG_STS_MSK 0xfb
#define RK817_CHRG_IN_OUT BIT(0)
#define RK817_CHRG_IN_IN BIT(1)

int rk817_charger_handle_irq(rk8xx_data *data){
	rk817_charger *charger=data?data->charger:NULL;
	uint8_t pending,status;
	int r;
	if(!charger||!charger->registered)return 0;
	if((r=rk8xx_read(data,RK817_CHRG_STS,&status))!=0)return r;
	pending=status&(RK817_CHRG_IN_OUT|RK817_CHRG_IN_IN);
	if(!pending)return 0;
	if(pending&RK817_CHRG_IN_IN){
		r=rk817_set_input_voltage(charger,4500000);
		if(!r)r=rk817_set_input_current(charger,1500000);
		if(r)log_warn("failed to restore RK817 input limits: %s",strerror(r));
	}
	power_supply_changed(charger->input);
	power_supply_changed(charger->battery);
	return rk8xx_write(data,RK817_CHRG_STS,pending);
}

int rk817_charger_mask_irq(rk8xx_data *data,bool mask){
	rk817_charger *charger=data?data->charger:NULL;
	uint8_t bits=RK817_CHRG_IN_OUT|RK817_CHRG_IN_IN;
	if(!charger||!charger->registered)return 0;
	return rk8xx_update_bits(data,RK817_CHRG_STS_MSK,bits,mask?bits:0);
}
