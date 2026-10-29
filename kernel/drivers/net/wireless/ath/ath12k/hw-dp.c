/* SPDX-License-Identifier: BSD-3-Clause-Clear */
/* Copyright (c) 2018-2021 The Linux Foundation. All rights reserved.
 * Copyright (c) Qualcomm Technologies, Inc. and/or its subsidiaries.
 */
#include<defines.h>
#include<errno.h>
#include"dp.h"
#include"wmi.h"

#define COMMON \
	.reo_base=0xa38000,.tcl_base=0xa44000,.wbm_base=0xa34000, \
	.wbm_idle=0xd3c,.wbm_release=0x37c,.wbm_complete=0xe08, \
	.num_tx=3,.num_mac=2,.num_error=1,.num_reo=8,.vdevs=4,.peers=16,.tids=32, \
	.tx_complete_entries=32768,.rx_release_entries=16384,.rx_completion=3, \
	.rx_buffer_size=2048, \
	.tx_buffers=512,.tx_buffer_size=2176,.tx_banks=7,.tx_bank_base=0xa4408c, \
	.status_words=28,.status_header=2,.tx_completion={0,2,4},.tx_rbm={5,7,9},.rx_rbm=6,.idle_rbm=1, \
	.wmi_init=ath12k_wmi_resources_wcn7850

const struct ath12k_dp_config ath12k_dp_wcn7850={
	COMMON,.rx_layout=&ath12k_rx_wcn7850,.reo_destination=0x4e4,.reo_reinject=0x304,.reo_exception=0x8a4,
	.reo_command=0x28c,.reo_status=0xa84,.reo_misc=0xb7c,.reo_aging=0xb08,
	.reo_cookie=0x54,.tcl=0x900,.command_words=12,.command_header=2,.rx_mac_entries=2048,.rx_buffers=8192,
};

const struct ath12k_dp_config ath12k_dp_wcn7860={
	COMMON,.rx_layout=&ath12k_rx_wcn7860,.reo_destination=0x500,.reo_reinject=0x320,.reo_exception=0x8c0,
	.reo_command=0x2a8,.reo_status=0xaa0,.reo_misc=0xba0,.reo_aging=0xb2c,
	.reo_cookie=0x70,.tcl=0x918,.command_words=10,.command_header=1,.rx_mac_entries=4096,.rx_buffers=16384,
};

int ath12k_dp_link_entries(const struct ath12k_dp_config*config,unsigned*entries){
	uint64_t tids,n,mpdu;
	unsigned count=2;
	if(!config||!entries||!config->tids)return EINVAL;
	tids=config->tids,mpdu=tids*128/6;
	n=mpdu+mpdu/12+tids*2*128/7+tids*128*4/6;
	if(n>0x7ffff)return E2BIG;
	while(count<n)count<<=1;
	if(count>0x7ffff)return E2BIG;
	*entries=count;
	return 0;
}

int ath12k_dp_layout(const struct ath12k_dp_config*c,unsigned type,
	struct ath12k_ring_layout*layout,unsigned*entries){
	struct ath12k_ring_layout l={.max_words=0xfffff,.words=8};
	unsigned count=0,index;
	int r;
	if(!c||!layout||!entries||type>=ATH12K_DP_RING_COUNT||
		c->num_tx>ATH12K_DP_MAX_TX||c->num_mac>ATH12K_DP_MAX_PHY||
		c->num_error>ATH12K_DP_MAX_PHY||c->num_reo>ATH12K_DP_MAX_REO)return EINVAL;
	if(type>=ATH12K_DP_TX&&type<ATH12K_DP_COMPLETE){
		index=type-ATH12K_DP_TX;
		if(index>=c->num_tx)return ENOENT;
		l.config=c->tcl_base+c->tcl+index*0x78,l.doorbell=c->tcl_base+0x2000+index*8;
		l.id=24+index,count=512;
	}else if(type>=ATH12K_DP_COMPLETE&&type<ATH12K_DP_RX_RELEASE){
		index=type-ATH12K_DP_COMPLETE;
		if(index>=c->num_tx)return ENOENT;
		index=c->tx_completion[index];
		if(index>=8)return EINVAL;
		l.config=c->wbm_base+c->wbm_complete+index*0x78,l.doorbell=c->wbm_base+0x30cc+index*8;
		l.id=128+index,l.destination=true,count=c->tx_complete_entries;
	}else if(type>=ATH12K_DP_REO&&type<ATH12K_DP_REFILL){
		index=type-ATH12K_DP_REO;
		if(index>=c->num_reo)return ENOENT;
		l.config=c->reo_base+c->reo_destination+index*0x78,l.doorbell=c->reo_base+0x304c+index*8;
		l.id=1+index,l.destination=true,count=2048;
	}else if(type>=ATH12K_DP_MON_STATUS&&type<ATH12K_DP_RX_MAC){
		index=type-ATH12K_DP_MON_STATUS;
		if(index>=c->num_mac)return ENOENT;
		l.id=185+index*8,l.words=2,l.firmware=true,l.max_words=0xffff,count=1024;
	}else if(type>=ATH12K_DP_RX_MAC&&type<ATH12K_DP_RX_ERROR){
		index=type-ATH12K_DP_RX_MAC;
		if(index>=c->num_mac)return ENOENT;
		l.id=161+index*8,l.words=2,l.firmware=true,l.max_words=0xffff,count=c->rx_mac_entries;
	}else if(type>=ATH12K_DP_RX_ERROR){
		index=type-ATH12K_DP_RX_ERROR;
		if(index>=c->num_error)return ENOENT;
		l.id=186+index*8,l.destination=l.firmware=true,l.max_words=0xffff,count=1024;
	}else switch(type){
		case ATH12K_DP_IDLE:
			l.config=c->wbm_base+c->wbm_idle,l.doorbell=c->wbm_base+0x30b8;
			l.id=120,l.words=2,l.idle=true;
			if((r=ath12k_dp_link_entries(c,&count)))return r;
			break;
		case ATH12K_DP_RELEASE:
			l.config=c->wbm_base+c->wbm_release,l.doorbell=c->wbm_base+0x3010;
			l.id=121,count=64;
			break;
		case ATH12K_DP_RX_RELEASE:
			if(c->rx_completion>=8)return EINVAL;
			l.config=c->wbm_base+c->wbm_complete+c->rx_completion*0x78;
			l.doorbell=c->wbm_base+0x30cc+c->rx_completion*8;
			l.id=128+c->rx_completion,l.destination=true,count=c->rx_release_entries;
			break;
		case ATH12K_DP_REINJECT:
			l.config=c->reo_base+c->reo_reinject,l.doorbell=c->reo_base+0x3028;
			l.id=16,count=32;
			break;
		case ATH12K_DP_EXCEPTION:
			l.config=c->reo_base+c->reo_exception,l.doorbell=c->reo_base+0x308c;
			l.id=0,l.destination=true,count=128;
			break;
		case ATH12K_DP_COMMAND:
			l.config=c->reo_base+c->reo_command,l.doorbell=c->reo_base+0x3020;
			l.id=20,l.words=c->command_words,count=256;
			break;
		case ATH12K_DP_STATUS:
			l.config=c->reo_base+c->reo_status,l.doorbell=c->reo_base+0x30ac;
			l.id=21,l.words=c->status_words,l.destination=true,count=2048;
			break;
		case ATH12K_DP_REFILL:
			l.id=160,l.words=2,l.firmware=true,l.max_words=0xffff,count=4096;
			break;
		default:return EINVAL;
	}
	*layout=l,*entries=count;
	return 0;
}
