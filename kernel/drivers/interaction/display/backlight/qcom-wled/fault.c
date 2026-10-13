/* SPDX-License-Identifier: GPL-2.0-only */
/* Qualcomm PMIC WLED fault handling and string detection. */

#include"qcom-wled.h"
#include<errno.h>
#include<kernel/time/timer.h>

int wled_fault_status(qcom_wled*wled,bool*ovp){
	uint8_t interrupt;
	uint8_t fault;
	int r;
	if(unlikely(!ovp))return EINVAL;
	if((r=wled_read(wled,wled->ctrl_base,WLED_CTRL_INT_RT_STS,&interrupt))!=0)return r;
	if((r=wled_read(wled,wled->ctrl_base,WLED_CTRL_FAULT_STATUS,&fault))!=0)return r;
	*ovp=!!(interrupt&WLED_INT_OVP);
	if(wled->version==4&&fault&WLED_FAULT_OVP)*ovp=true;
	if(wled->version==5&&fault&(WLED_FAULT_OVP|WLED5_FAULT_OVP_PREALARM))*ovp=true;
	return 0;
}

static unsigned wled_ovp_delay_us(qcom_wled*wled){
	static const unsigned delays_ms[]={1,2,4,8,12,16,20,24};
	uint8_t value;
	if(wled->version!=5)return 10000U;
	if(wled_read(wled,wled->ctrl_base,WLED5_CTRL_OVP_INT_CTL,&value)!=0)return 20000U;
	return delays_ms[value&WLED5_OVP_TIMER_MASK]*1000U;
}

int wled_auto_detect_locked(qcom_wled*wled){
	uint8_t original_sink;
	uint8_t valid=0;
	uint8_t test;
	bool original_module=wled->module_enabled;
	bool cabc=wled->version==4?wled->config.cabc:wled->config.cabc_sel!=0;
	bool ovp;
	int r;
	if(wled->version<4)return ENOTSUP;
	if((r=wled_read(wled,wled->sink_base,WLED4_SINK_CURRENT,&original_sink))!=0)return r;
	if((r=wled_update(wled,wled->ctrl_base,WLED_CTRL_MODULE_ENABLE,WLED_MODULE_ENABLE,0))!=0)return r;
	wled->module_enabled=false;
	if((r=wled4_set_brightness(wled,WLED_AUTO_DETECT_BRIGHTNESS))!=0)goto restore;
	if(cabc&&wled_cabc_set(wled,false)!=0){
		r=EIO;
		goto restore;
	}
	if((r=wled_write(wled,wled->sink_base,WLED4_SINK_CURRENT,0))!=0)goto restore;
	for(unsigned i=0;i<wled->config.num_strings;i++){
		unsigned string=wled->config.enabled_strings[i];
		test=(uint8_t)BIT(WLED4_SINK_CURRENT_SHIFT+string);
		if((r=wled_write(wled,wled->ctrl_base,WLED_CTRL_FEEDBACK,(uint8_t)(string+1U)))!=0)goto restore;
		if((r=wled_write(wled,wled->sink_base,WLED4_SINK_CURRENT,test))!=0)goto restore;
		r=wled_update(wled,wled->ctrl_base,WLED_CTRL_MODULE_ENABLE,WLED_MODULE_ENABLE,WLED_MODULE_ENABLE);
		if(r)goto restore;
		usleep(wled_ovp_delay_us(wled));
		if((r=wled_fault_status(wled,&ovp))!=0)goto restore;
		if(!ovp)valid|=test;
		if((r=wled_update(wled,wled->ctrl_base,WLED_CTRL_MODULE_ENABLE,WLED_MODULE_ENABLE,0))!=0)goto restore;
	}
	if(!valid){
		wled->disabled_by_short=true;
		r=ENODEV;
		goto restore;
	}
	if((r=wled_write(wled,wled->sink_base,WLED4_SINK_CURRENT,valid))!=0)goto restore;
	if(wled->version==4)for(unsigned i=0;i<wled->config.num_strings;i++){
		unsigned string=wled->config.enabled_strings[i];
		uint8_t value=valid&BIT(WLED4_SINK_CURRENT_SHIFT+string)?WLED4_STRING_MOD_MASK:0;
		if((r=wled_write(wled,wled->sink_base,WLED4_STRING_MOD_ENABLE(string),value))!=0)goto restore;
	}
	if(cabc&&(r=wled_cabc_set(wled,true))!=0)goto restore;
	if((r=wled_write(wled,wled->ctrl_base,WLED_CTRL_FEEDBACK,0))!=0)goto restore;
	if((r=wled_set_raw_brightness(wled,wled->brightness))!=0)goto restore;
	if((r=wled_sync(wled))!=0)goto restore;
	if(original_module){
		r=wled_update(wled,wled->ctrl_base,WLED_CTRL_MODULE_ENABLE,WLED_MODULE_ENABLE,WLED_MODULE_ENABLE);
		if(r)goto restore;
	}
	wled->module_enabled=original_module;
	return 0;
restore:
	(void)wled_update(wled,wled->ctrl_base,WLED_CTRL_MODULE_ENABLE,WLED_MODULE_ENABLE,0);
	wled->module_enabled=false;
	(void)wled_write(wled,wled->sink_base,WLED4_SINK_CURRENT,original_sink);
	(void)wled_write(wled,wled->ctrl_base,WLED_CTRL_FEEDBACK,0);
	(void)wled_set_raw_brightness(wled,wled->brightness);
	(void)wled_sync(wled);
	if(cabc)(void)wled_cabc_set(wled,true);
	if(original_module)(void)wled_update(wled,wled->ctrl_base,WLED_CTRL_MODULE_ENABLE,WLED_MODULE_ENABLE,WLED_MODULE_ENABLE);
	wled->module_enabled=original_module;
	return r;
}
