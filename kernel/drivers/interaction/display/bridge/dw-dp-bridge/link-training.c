/*
 * Copyright (C) 2026 BigfootACA <bigfoot@classfun.cn>
 * SPDX-License-Identifier: LGPL-3.0-or-later
 * Synopsys DesignWare DisplayPort transmitter core.
 */

#define TAG "dw-dp"
#include<defines.h>
#include<assert.h>
#include<errno.h>
#include<stdint.h>
#include<stddef.h>
#include<stdbool.h>
#include<string.h>
#include<stdlib.h>
#include<limits.h>
#include<kernel/core/kernel.h>
#include<kernel/core/log.h>
#include<kernel/mm/mmio.h>
#include<kernel/core/irq.h>
#include"dw-dp-internal.h"

uint32_t dp_read(const dw_dp*dp,unsigned reg){
	return mmio_read32(dp->base+reg);
}

void dp_write(dw_dp*dp,unsigned reg,uint32_t value){
	mmio_write32(dp->base+reg,value);
}

void dp_mod(dw_dp*dp,unsigned reg,uint32_t mask,uint32_t value){
	dp_write(dp,reg,(dp_read(dp,reg)&~mask)|(value&mask));
}

uint8_t dp_link_rate_code(uint32_t rate_khz){
	switch(rate_khz){
		case 162000U:return 0x06U;
		case 270000U:return 0x0aU;
		case 540000U:return 0x14U;
		case 810000U:return 0x1eU;
		default:return 0;
	}
}

bool dw_dp_irq(unsigned irq,void*arg){
	dw_dp*dp=arg;
	uint32_t general,hpd;
	bool handled=false;
	(void)irq;
	if(unlikely(!dp))return false;
	general=dp_read(dp,DW_DP_GENERAL_INTERRUPT);
	if(general&DP_AUX_REPLY_EVENT){
		dp_write(dp,DW_DP_GENERAL_INTERRUPT,DP_AUX_REPLY_EVENT);
		__atomic_store_n(&dp->aux_done,true,__ATOMIC_RELEASE);
		handled=true;
	}
	if(general&DP_AUX_COMMAND_INVALID){
		dp_write(dp,DW_DP_GENERAL_INTERRUPT,DP_AUX_COMMAND_INVALID);
		__atomic_store_n(&dp->aux_done,true,__ATOMIC_RELEASE);
		handled=true;
	}
	if(general&DP_HPD_EVENT){
		hpd=dp_read(dp,DW_DP_HPD_STATUS);
		dp_write(dp,DW_DP_HPD_STATUS,hpd&(DP_HPD_HOT_UNPLUG|DP_HPD_HOT_PLUG|DP_HPD_IRQ));
		dp_write(dp,DW_DP_GENERAL_INTERRUPT,DP_HPD_EVENT);
		handled=true;
	}
	return handled;
}

int dp_power_on(dw_dp*dp){
	phy_configure_opts_dp options;
	int r;
	if(dp->phy_powered)return 0;
	memzero(&options,sizeof(options));
	options.link_rate=(dp->selected_rate_khz?:dp->data.max_link_rate_khz)/100U;
	options.lanes=dp->selected_lanes?:dp->data.max_lanes;
	options.set_rate=true;
	options.set_lanes=true;
	if((r=phy_configure(dp->data.dp_phy,&options))!=0)return r;
	if((r=phy_power_on(dp->data.dp_phy))!=0)return r;
	dp->phy_powered=true;
	return 0;
}

void dp_power_off(dw_dp*dp){
	if(!dp||!dp->phy_powered)return;
	phy_power_off(dp->data.dp_phy);
	dp->phy_powered=false;
}

static void dp_aux_write_data(dw_dp*dp,const uint8_t*data,size_t size){
	for(size_t at=0;at<size;at+=4U){
		uint32_t value=0;
		for(size_t i=0;i<4U&&at+i<size;i++)
			value|=(uint32_t)data[at+i]<<(i*8U);
		dp_write(dp,DW_DP_AUX_DATA0+(unsigned)at,value);
	}
}

static void dp_aux_read_data(dw_dp*dp,uint8_t*data,size_t size){
	for(size_t at=0;at<size;at+=4U){
		uint32_t value=dp_read(dp,DW_DP_AUX_DATA0+(unsigned)at);
		for(size_t i=0;i<4U&&at+i<size;i++)
			data[at+i]=(uint8_t)(value>>(i*8U));
	}
}

static int dp_aux_wait(dw_dp*dp){
	for(unsigned timeout=10000U;timeout;timeout--){
		uint32_t general=dp_read(dp,DW_DP_GENERAL_INTERRUPT);
		if(general&(DP_AUX_REPLY_EVENT|DP_AUX_COMMAND_INVALID)){
			dp_write(dp,DW_DP_GENERAL_INTERRUPT,general&(DP_AUX_REPLY_EVENT|DP_AUX_COMMAND_INVALID));
			return general&DP_AUX_COMMAND_INVALID?EINVAL:0;
		}
		if(__atomic_load_n(&dp->aux_done,__ATOMIC_ACQUIRE))return 0;
		usleep(1);
	}
	return ETIMEDOUT;
}

int dp_aux_transfer(display_dp_aux*aux,uint8_t request,uint32_t address,void*buffer,size_t size){
	dw_dp*dp=aux?aux->private:NULL;
	uint8_t*bytes=buffer;
	bool read=!!(request&DISPLAY_DP_AUX_I2C_READ);
	bool invalid;
	unsigned retries=0;
	int r;
	invalid=!dp||!dp->phy_powered||address>0xfffffU||size>16U||(!buffer&&size);
	if(unlikely(invalid))return -EINVAL;
	if((r=mutex_lock(&dp->aux_lock))!=0)return -r;
retry:
	if(!read&&size)dp_aux_write_data(dp,bytes,size);
	__atomic_store_n(&dp->aux_done,false,__ATOMIC_RELEASE);
	dp_write(dp,DW_DP_GENERAL_INTERRUPT,DP_AUX_REPLY_EVENT|DP_AUX_COMMAND_INVALID);
	dp_write(
		dp,DW_DP_AUX_CMD,
		(uint32_t)(request&0xfU)<<DP_AUX_CMD_SHIFT|
		(address&0xfffffU)<<DP_AUX_ADDRESS_SHIFT|
		(size?(uint32_t)(size-1U):DP_AUX_I2C_ADDR_ONLY)
	);
	r=dp_aux_wait(dp);
	if(!r){
		uint32_t status=dp_read(dp,DW_DP_AUX_STATUS);
		unsigned reply=(status&DP_AUX_REPLY_MASK)>>DP_AUX_REPLY_SHIFT;
		if(status&DP_AUX_TIMEOUT)r=ETIMEDOUT;
		else if(reply==2U||reply==8U)r=EAGAIN;
		else if(reply)r=EIO;
		else if(read&&size){
			unsigned count=(status&DP_AUX_BYTES_MASK)>>DP_AUX_BYTES_SHIFT;
			if(count&&count!=size&&count!=size+1U)r=EPROTO;
			else dp_aux_read_data(dp,bytes,size);
		}
	}
	if(r==EAGAIN&&retries++<DP_AUX_RETRIES){
		usleep(400);
		goto retry;
	}
	mutex_unlock(&dp->aux_lock);
	return r?-r:(int)size;
}

static uint32_t dp_training_delay_us(const dw_dp*dp,bool recovery){
	unsigned interval=dp->link.training_interval;
	if(!interval)return recovery?100U:400U;
	return 4000U<<(MIN(interval,5U)-1U);
}

static bool dp_clock_recovery_ok(const uint8_t status[6],unsigned lanes){
	for(unsigned lane=0;lane<lanes;lane++)
		if(!((status[lane/2U]>>((lane&1U)*4U))&DP_LANE_CR_DONE))
			return false;
	return true;
}

static bool dp_channel_eq_ok(const uint8_t status[6],unsigned lanes){
	const uint8_t mask=DP_LANE_CR_DONE|DP_LANE_CHANNEL_EQ_DONE|DP_LANE_SYMBOL_LOCKED;
	if(!(status[2]&DP_INTERLANE_ALIGN_DONE))return false;
	for(unsigned lane=0;lane<lanes;lane++){
		uint8_t value=(status[lane/2U]>>((lane&1U)*4U))&0xfU;
		if((value&mask)!=mask)return false;
	}
	return true;
}

static void dp_adjust_levels(const uint8_t status[6],unsigned lanes,unsigned voltage[4],unsigned pre[4]){
	for(unsigned lane=0;lane<lanes;lane++){
		uint8_t value=(status[4U+lane/2U]>>((lane&1U)*4U))&0xfU;
		voltage[lane]=MIN((unsigned)(value&3U),3U);
		pre[lane]=MIN((unsigned)((value>>2U)&3U),3U-voltage[lane]);
	}
}

static int dp_program_levels(dw_dp*dp,unsigned voltage[4],unsigned pre[4]){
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
		lane_set[lane]=(uint8_t)(voltage[lane]|pre[lane]<<DP_TRAIN_PRE_SHIFT);
		if(voltage[lane]>=3U)lane_set[lane]|=DP_TRAIN_MAX_SWING;
		if(pre[lane]>=3U-voltage[lane])lane_set[lane]|=DP_TRAIN_MAX_PRE;
	}
	if((r=phy_configure(dp->data.dp_phy,&options))!=0)return r;
	return display_dp_dpcd_write(&dp->aux,DP_DPCD_TRAINING_LANE0_SET,lane_set,dp->selected_lanes);
}

static int dp_set_pattern(dw_dp*dp,uint8_t pattern){
	uint8_t sink=pattern;
	unsigned source;
	int r;
	switch(pattern){
		case DP_TRAINING_DISABLE:source=0;break;
		case DP_TRAINING_PATTERN_1:source=1;break;
		case DP_TRAINING_PATTERN_2:source=2;break;
		case DP_TRAINING_PATTERN_3:source=3;break;
		case DP_TRAINING_PATTERN_4:source=4;break;
		default:return EINVAL;
	}
	if(pattern&&pattern!=DP_TRAINING_PATTERN_4){
		sink|=DP_LINK_SCRAMBLING_DISABLE;
		dp_mod(dp,DW_DP_CCTL,DP_SCRAMBLE_DISABLE,DP_SCRAMBLE_DISABLE);
	}else dp_mod(dp,DW_DP_CCTL,DP_SCRAMBLE_DISABLE,0);
	dp_mod(dp,DW_DP_PHYIF_CTRL,DP_PHY_PATTERN_MASK,source);
	r=display_dp_dpcd_write(&dp->aux,DP_DPCD_TRAINING_PATTERN_SET,&sink,1);
	return r;
}

static int dp_read_link_status(dw_dp*dp,uint8_t status[6]){
	return display_dp_dpcd_read(&dp->aux,DP_DPCD_LANE_STATUS,status,6);
}

static int dp_train_clock_recovery(dw_dp*dp){
	unsigned voltage[4]={0},pre[4]={0};
	unsigned last[4]={UINT_MAX,UINT_MAX,UINT_MAX,UINT_MAX};
	uint8_t status[6];
	int r;
	if((r=dp_set_pattern(dp,DP_TRAINING_PATTERN_1))!=0)return r;
	if((r=dp_program_levels(dp,voltage,pre))!=0)return r;
	for(unsigned attempt=0;attempt<10U;attempt++){
		usleep(dp_training_delay_us(dp,true));
		if((r=dp_read_link_status(dp,status))!=0)return r;
		if(dp_clock_recovery_ok(status,dp->selected_lanes))return 0;
		dp_adjust_levels(status,dp->selected_lanes,voltage,pre);
		bool unchanged=true,maximum=true;
		for(unsigned lane=0;lane<dp->selected_lanes;lane++){
			if(last[lane]!=voltage[lane])unchanged=false;
			if(voltage[lane]<3U)maximum=false;
			last[lane]=voltage[lane];
		}
		if(unchanged&&maximum)return EIO;
		if((r=dp_program_levels(dp,voltage,pre))!=0)return r;
	}
	return ETIMEDOUT;
}

static int dp_train_channel_eq(dw_dp*dp){
	unsigned voltage[4]={0},pre[4]={0};
	uint8_t status[6];
	uint8_t pattern=dp->link.tps4_supported?DP_TRAINING_PATTERN_4:dp->link.tps3_supported?DP_TRAINING_PATTERN_3:DP_TRAINING_PATTERN_2;
	int r;
	if((r=dp_read_link_status(dp,status))!=0)return r;
	dp_adjust_levels(status,dp->selected_lanes,voltage,pre);
	if((r=dp_set_pattern(dp,pattern))!=0)return r;
	if((r=dp_program_levels(dp,voltage,pre))!=0)return r;
	for(unsigned attempt=0;attempt<8U;attempt++){
		usleep(dp_training_delay_us(dp,false));
		if((r=dp_read_link_status(dp,status))!=0)return r;
		if(!dp_clock_recovery_ok(status,dp->selected_lanes))return EAGAIN;
		if(dp_channel_eq_ok(status,dp->selected_lanes))return 0;
		dp_adjust_levels(status,dp->selected_lanes,voltage,pre);
		if((r=dp_program_levels(dp,voltage,pre))!=0)return r;
	}
	return ETIMEDOUT;
}

int dp_train_link(dw_dp*dp){
	int r=dp_train_clock_recovery(dp);
	if(!r)r=dp_train_channel_eq(dp);
	int clear=dp_set_pattern(dp,DP_TRAINING_DISABLE);
	return r?:clear;
}

int dp_sink_configure(dw_dp*dp,bool enhanced){
	uint8_t values[2],value;
	int r;
	if(dp->link.use_rate_table){
		unsigned index;
		for(index=0;index<dp->link.supported_rate_count;index++)
			if(dp->link.supported_rates_khz[index]==dp->selected_rate_khz)break;
		if(index==dp->link.supported_rate_count)return ENOTSUP;
		value=(uint8_t)index;
		if((r=display_dp_dpcd_write(&dp->aux,DP_DPCD_LINK_RATE_SET,&value,1))!=0)return r;
		values[0]=0;
	}else{
		values[0]=dp_link_rate_code(dp->selected_rate_khz);
		if(!values[0])return ENOTSUP;
	}
	values[1]=(uint8_t)dp->selected_lanes|(enhanced?DP_LANE_COUNT_ENHANCED:0);
	if((r=display_dp_dpcd_write(&dp->aux,DP_DPCD_LINK_BW_SET,values,sizeof(values)))!=0)return r;
	values[0]=dp->link.downspread_supported?DP_SPREAD_AMP_0_5:0;
	values[1]=DP_SET_ANSI_8B10B;
	return display_dp_dpcd_write(&dp->aux,DP_DPCD_DOWNSPREAD_CTRL,values,sizeof(values));
}
