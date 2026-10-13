/*
 * Copyright (C) 2026 BigfootACA <bigfoot@classfun.cn>
 * SPDX-License-Identifier: LGPL-3.0-or-later
 * Analogix DisplayPort/eDP transmitter core.
 */

#define TAG "analogix-dp"
#include<defines.h>
#include<assert.h>
#include<errno.h>
#include<limits.h>
#include<stdint.h>
#include<stddef.h>
#include<stdbool.h>
#include<string.h>
#include<stdlib.h>
#include<kernel/core/kernel.h>
#include<kernel/core/log.h>
#include<kernel/mm/mmio.h>
#include<kernel/core/irq.h>
#include"analogix-dp-internal.h"

uint32_t ax_read(const analogix_dp*dp,unsigned reg){
	return mmio_read32(dp->base+reg);
}

void ax_write(analogix_dp*dp,unsigned reg,uint32_t value){
	mmio_write32(dp->base+reg,value);
}

void ax_mod(analogix_dp*dp,unsigned reg,uint32_t mask,uint32_t value){
	ax_write(dp,reg,(ax_read(dp,reg)&~mask)|(value&mask));
}

uint8_t ax_rate_code(uint32_t rate){
	switch(rate){
		case 162000U:return 0x06;
		case 270000U:return 0x0a;
		case 540000U:return 0x14;
		default:return 0;
	}
}

static void ax_init_aux(analogix_dp*dp){
	ax_write(dp,AX_INT_STA,AX_REPLY_RECEIVED|AX_AUX_ERROR);
	ax_mod(dp,AX_FUNC_EN_2,AX_AUX_FUNC_DISABLE,AX_AUX_FUNC_DISABLE);
	usleep(10);
	ax_write(dp,AX_AUX_HW_RETRY,0);
	ax_write(dp,AX_AUX_CH_DEFER,AX_DEFER_ENABLE|1U);
	ax_mod(dp,AX_FUNC_EN_2,AX_AUX_FUNC_DISABLE,0);
}

void ax_init_hw(analogix_dp*dp){
	ax_write(dp,AX_TX_SW_RESET,AX_RESET_DP_TX);
	usleep(20);
	ax_write(dp,AX_FUNC_EN_1,AX_RK_VID_CAP_DISABLE|AX_RK_VID_FIFO_DISABLE|AX_SW_FUNC_DISABLE);
	ax_write(dp,AX_FUNC_EN_2,AX_SSC_FUNC_DISABLE|AX_AUX_FUNC_DISABLE|AX_SERDES_FIFO_DISABLE|AX_LS_CLK_DISABLE);
	ax_write(dp,AX_SYS_CTL_1,0);
	ax_write(dp,AX_SYS_CTL_2,0x40);
	ax_write(dp,AX_SYS_CTL_3,dp->data.force_hpd?AX_FORCE_HPD|AX_HPD_CONTROL:0);
	ax_write(dp,AX_SYS_CTL_4,0);
	ax_write(dp,AX_HPD_DEGLITCH_L,0x5e);
	ax_write(dp,AX_HPD_DEGLITCH_H,0x1a);
	ax_write(dp,AX_LINK_DEBUG_CTL,0x10);
	ax_write(dp,AX_PHY_TEST,0);
	ax_write(dp,AX_SOC_GENERAL_CTL,0x101);
	ax_write(dp,AX_INT_CTL,3);
	ax_write(dp,AX_COMMON_INT_STA_1,0xff);
	ax_write(dp,AX_COMMON_INT_STA_2,0x4f);
	ax_write(dp,AX_COMMON_INT_STA_3,0xe0);
	ax_write(dp,AX_COMMON_INT_STA_4,0xe7);
	ax_write(dp,AX_INT_STA,0x63);
	ax_write(dp,AX_COMMON_INT_MASK_1,0);
	ax_write(dp,AX_COMMON_INT_MASK_2,0);
	ax_write(dp,AX_COMMON_INT_MASK_3,0);
	ax_write(dp,AX_COMMON_INT_MASK_4,0xe7);
	ax_write(dp,AX_INT_STA_MASK,AX_INT_HPD|AX_REPLY_RECEIVED|AX_AUX_ERROR);
	ax_init_aux(dp);
}

bool ax_irq(unsigned irq,void*arg){
	analogix_dp*dp=arg;
	uint32_t common,status;
	bool handled=false;
	(void)irq;
	if(unlikely(!dp))return false;
	common=ax_read(dp,AX_COMMON_INT_STA_4);
	status=ax_read(dp,AX_INT_STA);
	if(common&(AX_HOTPLUG_CHANGE|AX_HPD_LOST|AX_PLUG)){
		ax_write(dp,AX_COMMON_INT_STA_4,common&(AX_HOTPLUG_CHANGE|AX_HPD_LOST|AX_PLUG));
		handled=true;
	}
	if(status&AX_INT_HPD){
		ax_write(dp,AX_INT_STA,AX_INT_HPD);
		handled=true;
	}
	return handled;
}

int ax_power_on(analogix_dp*dp){
	phy_configure_opts_dp options;
	int r;
	if(dp->phy_powered)return 0;
	if(dp->data.dp_phy){
		memzero(&options,sizeof(options));
		options.link_rate=(dp->selected_rate_khz?:dp->data.max_link_rate_khz)/100U;
		options.lanes=dp->selected_lanes?:dp->data.max_lanes;
		options.ssc=dp->data.ssc;
		options.set_rate=true;
		options.set_lanes=true;
		if((r=phy_configure(dp->data.dp_phy,&options))!=0)return r;
		if((r=phy_power_on(dp->data.dp_phy))!=0)return r;
	}else{
		ax_write(dp,AX_PHY_PD,0);
		ax_mod(dp,AX_PLL_CTL,AX_PLL_POWER_DOWN,0);
		for(unsigned timeout=10000;timeout;timeout--){
			if(ax_read(dp,AX_DEBUG_CTL)&AX_PLL_LOCK)break;
			if(timeout==1)return ETIMEDOUT;
			usleep(1);
		}
	}
	ax_mod(dp,AX_FUNC_EN_2,AX_SERDES_FIFO_DISABLE|AX_LS_CLK_DISABLE|AX_AUX_FUNC_DISABLE,0);
	dp->phy_powered=true;
	return 0;
}

void ax_power_off(analogix_dp*dp){
	if(!dp||!dp->phy_powered)return;
	if(dp->data.dp_phy)phy_power_off(dp->data.dp_phy);
	else ax_write(dp,AX_PHY_PD,AX_PHY_ALL_POWER_DOWN);
	dp->phy_powered=false;
}

int ax_aux_transfer(display_dp_aux*aux,uint8_t request,uint32_t address,void*buffer,size_t size){
	analogix_dp*dp=aux?aux->private:NULL;
	uint8_t*bytes=buffer;
	uint32_t command,status;
	bool invalid;
	unsigned retries=0;
	int r=0;
	invalid=!dp||!dp->phy_powered||address>0xfffffU||size>16U||(!buffer&&size);
	if(unlikely(invalid))return -EINVAL;
	if((r=mutex_lock(&dp->aux_lock))!=0)return -r;
retry:
	ax_write(dp,AX_BUFFER_DATA_CTL,AX_BUFFER_CLEAR);
	command=(uint32_t)(size?(size-1U):0U)<<4;
	if(request&DISPLAY_DP_AUX_NATIVE_WRITE)command|=AX_AUX_NATIVE;
	if(request&DISPLAY_DP_AUX_I2C_READ)command|=AX_AUX_READ;
	if(request&DP_AUX_I2C_MOT)command|=AX_AUX_MOT;
	ax_write(dp,AX_AUX_CH_CTL_1,command);
	ax_write(dp,AX_AUX_ADDR_7_0,address&0xffU);
	ax_write(dp,AX_AUX_ADDR_15_8,(address>>8)&0xffU);
	ax_write(dp,AX_AUX_ADDR_19_16,(address>>16)&0xfU);
	if(!(request&DISPLAY_DP_AUX_I2C_READ))for(size_t i=0;i<size;i++)
		ax_write(dp,AX_BUF_DATA((unsigned)i),bytes[i]);
	ax_write(dp,AX_INT_STA,AX_REPLY_RECEIVED|AX_AUX_ERROR);
	ax_write(dp,AX_AUX_CH_CTL_2,AX_AUX_ENABLE|(!size?AX_AUX_ADDR_ONLY:0));
	for(unsigned timeout=20000U;timeout;timeout--){
		if(!(ax_read(dp,AX_AUX_CH_CTL_2)&AX_AUX_ENABLE))break;
		if(timeout==1U){
			r=ETIMEDOUT;
			goto done;
		}
		usleep(25);
	}
	for(unsigned timeout=20000U;timeout;timeout--){
		status=ax_read(dp,AX_INT_STA);
		if(status&(AX_REPLY_RECEIVED|AX_AUX_ERROR))break;
		if(timeout==1U){
			r=ETIMEDOUT;
			goto done;
		}
		usleep(1);
	}
	if(status&AX_AUX_ERROR){
		unsigned aux_status=ax_read(dp,AX_AUX_CH_STA)&AX_AUX_STATUS_MASK;
		ax_write(dp,AX_INT_STA,AX_AUX_ERROR);
		r=aux_status==AX_AUX_STATUS_TIMEOUT?ETIMEDOUT:EIO;
		goto done;
	}
	ax_write(dp,AX_INT_STA,AX_REPLY_RECEIVED);
	status=ax_read(dp,AX_AUX_RX_COMM);
	if(status==AX_AUX_NATIVE_DEFER||status==AX_AUX_I2C_DEFER)r=EAGAIN;
	else if(request&DISPLAY_DP_AUX_I2C_READ)
		for(size_t i=0;i<size;i++)bytes[i]=(uint8_t)ax_read(dp,AX_BUF_DATA((unsigned)i));
done:
	if(r==EAGAIN&&retries++<7U){
		usleep(400);
		goto retry;
	}
	if(r)ax_init_aux(dp);
	mutex_unlock(&dp->aux_lock);
	return r?-r:(int)size;
}

static uint32_t ax_train_delay(const analogix_dp*dp,bool recovery){
	unsigned interval=dp->link.training_interval;
	if(!interval)return recovery?100U:400U;
	return 4000U<<(MIN(interval,5U)-1U);
}

static bool ax_clock_ok(const uint8_t status[6],unsigned lanes){
	for(unsigned lane=0;lane<lanes;lane++)
		if(!((status[lane/2U]>>((lane&1U)*4U))&DP_LANE_CR_DONE))return false;
	return true;
}

static bool ax_eq_ok(const uint8_t status[6],unsigned lanes){
	const uint8_t mask=DP_LANE_CR_DONE|DP_LANE_EQ_DONE|DP_LANE_SYMBOL_LOCKED;
	if(!(status[2]&DP_INTERLANE_ALIGN_DONE))return false;
	for(unsigned lane=0;lane<lanes;lane++){
		uint8_t value=(status[lane/2U]>>((lane&1U)*4U))&0xfU;
		if((value&mask)!=mask)return false;
	}
	return true;
}

static void ax_adjust(const uint8_t status[6],unsigned lanes,unsigned voltage[4],unsigned pre[4]){
	for(unsigned lane=0;lane<lanes;lane++){
		uint8_t value=(status[4U+lane/2U]>>((lane&1U)*4U))&0xfU;
		voltage[lane]=MIN((unsigned)(value&3U),3U);
		pre[lane]=MIN((unsigned)((value>>2U)&3U),3U-voltage[lane]);
	}
}

static int ax_program_levels(analogix_dp*dp,unsigned voltage[4],unsigned pre[4]){
	phy_configure_opts_dp options;
	uint8_t lane_set[4];
	int r;
	memzero(&options,sizeof(options));
	options.link_rate=dp->selected_rate_khz/100U;
	options.lanes=dp->selected_lanes;
	options.set_voltages=true;
	for(unsigned lane=0;lane<dp->selected_lanes;lane++){
		options.voltage[lane]=voltage[lane];
		options.pre[lane]=pre[lane];
		lane_set[lane]=(uint8_t)(voltage[lane]|pre[lane]<<DP_PRE_SHIFT);
		if(voltage[lane]>=3U)lane_set[lane]|=DP_MAX_SWING;
		if(pre[lane]>=3U-voltage[lane])lane_set[lane]|=DP_MAX_PRE;
		ax_write(dp,AX_LANE_TRAINING(lane),lane_set[lane]);
	}
	if(dp->data.dp_phy&&(r=phy_configure(dp->data.dp_phy,&options))!=0)return r;
	return display_dp_dpcd_write(&dp->aux,DP_DPCD_TRAINING_LANE0_SET,lane_set,dp->selected_lanes);
}

static int ax_set_pattern(analogix_dp*dp,unsigned pattern){
	uint8_t sink=(uint8_t)pattern;
	uint32_t source=0;
	if(pattern){
		sink|=DP_SCRAMBLING_DISABLE;
		source=AX_SCRAMBLING_DISABLE|(pattern==1U?AX_PATTERN_1:AX_PATTERN_2);
	}
	ax_write(dp,AX_TRAINING_PATTERN,source);
	return display_dp_dpcd_write(&dp->aux,DP_DPCD_TRAINING_PATTERN_SET,&sink,1);
}

int ax_train(analogix_dp*dp){
	unsigned voltage[4]={0},pre[4]={0},last[4]={UINT_MAX,UINT_MAX,UINT_MAX,UINT_MAX};
	uint8_t status[6];
	int r;
	if((r=ax_set_pattern(dp,1))!=0)return r;
	if((r=ax_program_levels(dp,voltage,pre))!=0)return r;
	for(unsigned attempt=0;attempt<10U;attempt++){
		usleep(ax_train_delay(dp,true));
		if((r=display_dp_dpcd_read(&dp->aux,DP_DPCD_LANE_STATUS,status,sizeof(status)))!=0)return r;
		if(ax_clock_ok(status,dp->selected_lanes))goto equalize;
		ax_adjust(status,dp->selected_lanes,voltage,pre);
		bool unchanged=true;
		for(unsigned lane=0;lane<dp->selected_lanes;lane++){
			if(last[lane]!=voltage[lane])unchanged=false;
			last[lane]=voltage[lane];
		}
		if(unchanged&&voltage[0]>=3U)return EIO;
		if((r=ax_program_levels(dp,voltage,pre))!=0)return r;
	}
	return ETIMEDOUT;
equalize:
	ax_adjust(status,dp->selected_lanes,voltage,pre);
	if((r=ax_set_pattern(dp,2))!=0)return r;
	if((r=ax_program_levels(dp,voltage,pre))!=0)return r;
	for(unsigned attempt=0;attempt<8U;attempt++){
		usleep(ax_train_delay(dp,false));
		if((r=display_dp_dpcd_read(&dp->aux,DP_DPCD_LANE_STATUS,status,sizeof(status)))!=0)return r;
		if(!ax_clock_ok(status,dp->selected_lanes))return EAGAIN;
		if(ax_eq_ok(status,dp->selected_lanes)){
			r=ax_set_pattern(dp,0);
			return r;
		}
		ax_adjust(status,dp->selected_lanes,voltage,pre);
		if((r=ax_program_levels(dp,voltage,pre))!=0)return r;
	}
	(void)ax_set_pattern(dp,0);
	return ETIMEDOUT;
}
