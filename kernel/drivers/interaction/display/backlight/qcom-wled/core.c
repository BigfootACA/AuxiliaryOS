/* SPDX-License-Identifier: GPL-2.0-only */
/* Qualcomm PMIC WLED register access and backlight control. */

#define TAG "qcom-wled"
#include"qcom-wled.h"
#include<errno.h>
#include<stdint.h>
#include<stdbool.h>
#include<libfdt.h>
#include<kernel/core/fdt.h>
#include<kernel/core/irq.h>
#include<kernel/core/of.h>
#include<kernel/time/timer.h>

bool wled_property_present(qcom_wled*wled,const char*name){
	fdt tree=wled&&wled->dev?device_get_fdt(wled->dev):NULL;
	return tree&&fdt_getprop(tree,wled->dev->of.node,name,NULL);
}

static int wled_address(qcom_wled*wled,uint16_t base,uint16_t offset,uint16_t*address){
	if(unlikely(!wled||!address||base>UINT16_MAX-offset))return ERANGE;
	*address=(uint16_t)(base+offset);
	return 0;
}

int wled_read(qcom_wled*wled,uint16_t base,uint16_t offset,uint8_t*value){
	uint16_t address;
	int r;
	if(unlikely(!value))return EINVAL;
	if((r=wled_address(wled,base,offset,&address))!=0)return r;
	return spmi_read(&wled->spmi,address,value,1);
}

int wled_write(qcom_wled*wled,uint16_t base,uint16_t offset,uint8_t value){
	uint16_t address;
	int r;
	if((r=wled_address(wled,base,offset,&address))!=0)return r;
	return spmi_write(&wled->spmi,address,&value,1);
}

static int wled_write16(qcom_wled*wled,uint16_t base,uint16_t offset,uint16_t value){
	uint16_t address;
	uint8_t bytes[2]={(uint8_t)value,(uint8_t)(value>>8)};
	int r;
	if((r=wled_address(wled,base,offset,&address))!=0)return r;
	return spmi_write(&wled->spmi,address,bytes,sizeof(bytes));
}

int wled_update(qcom_wled*wled,uint16_t base,uint16_t offset,uint8_t mask,uint8_t value){
	uint16_t address;
	int r;
	if((r=wled_address(wled,base,offset,&address))!=0)return r;
	return spmi_update_bits(&wled->spmi,address,mask,value);
}

static int wled3_set_brightness(qcom_wled*wled,unsigned brightness){
	int r;
	for(unsigned i=0;i<wled->config.num_strings;i++){
		unsigned string=wled->config.enabled_strings[i];
		r=wled_write16(wled,wled->ctrl_base,WLED3_SINK_BRIGHTNESS(string),(uint16_t)(brightness&WLED3_BRIGHTNESS_MAX));
		if(r)return r;
	}
	return 0;
}

int wled4_set_brightness(qcom_wled*wled,unsigned brightness){
	unsigned low=wled->max_brightness*4U/1000U;
	int r;
	if(brightness&&brightness<low)brightness=low;
	for(unsigned i=0;i<wled->config.num_strings;i++){
		unsigned string=wled->config.enabled_strings[i];
		r=wled_write16(wled,wled->sink_base,WLED4_SINK_BRIGHTNESS(string),(uint16_t)(brightness&WLED3_BRIGHTNESS_MAX));
		if(r)return r;
	}
	return 0;
}

static int wled5_set_brightness(qcom_wled*wled,unsigned brightness){
	unsigned low=wled->max_brightness/1000U;
	uint16_t offset=wled->config.mod_sel==WLED_MOD_A?WLED5_MOD_A_BRIGHTNESS:WLED5_MOD_B_BRIGHTNESS;
	if(brightness&&brightness<low)brightness=low;
	return wled_write16(wled,wled->sink_base,offset,(uint16_t)(brightness&WLED5_BRIGHTNESS_MAX_15BIT));
}

int wled_set_raw_brightness(qcom_wled*wled,unsigned brightness){
	switch(wled->version){
		case 3:return wled3_set_brightness(wled,brightness);
		case 4:return wled4_set_brightness(wled,brightness);
		case 5:return wled5_set_brightness(wled,brightness);
		default:return ENOTSUP;
	}
}

int wled_sync(qcom_wled*wled){
	uint8_t mask;
	uint8_t value;
	int r;
	if(wled->version<5){
		mask=(uint8_t)(BIT(wled->max_string_count)-1U);
		if(wled->config.sync_write_delay)usleep(wled->config.sync_write_delay);
		if((r=wled_update(wled,wled->sink_base,WLED3_SINK_SYNC,mask,0))!=0)return r;
		if(wled->config.sync_write_delay)usleep(wled->config.sync_write_delay);
		return wled_update(wled,wled->sink_base,WLED3_SINK_SYNC,mask,mask);
	}
	if((r=wled_update(wled,wled->sink_base,WLED5_MOD_SYNC,WLED5_SYNC_MASK,0))!=0)return r;
	value=wled->config.mod_sel==WLED_MOD_A?WLED5_SYNC_A:WLED5_SYNC_B;
	return wled_update(wled,wled->sink_base,WLED5_MOD_SYNC,WLED5_SYNC_MASK,value);
}

int wled_module_set(qcom_wled*wled,bool enable){
	int r;
	if(enable&&wled->disabled_by_short)return ENXIO;
	if((r=wled_update(wled,wled->ctrl_base,WLED_CTRL_MODULE_ENABLE,WLED_MODULE_ENABLE,enable?WLED_MODULE_ENABLE:0))!=0)return r;
	wled->module_enabled=enable;
	if(wled->ovp_irq_registered){
		if(enable){
			msleep(10);
			irq_enable(wled->ovp_irq);
		}else irq_disable(wled->ovp_irq);
	}
	return 0;
}

int wled_cabc_set(qcom_wled*wled,bool enable){
	uint16_t offset;
	uint8_t value;
	int r;
	if(wled->version==4){
		for(unsigned i=0;i<wled->config.num_strings;i++){
			unsigned string=wled->config.enabled_strings[i];
			r=wled_update(wled,wled->sink_base,WLED4_STRING_CABC(string),WLED4_STRING_CABC_MASK,enable?WLED4_STRING_CABC_MASK:0);
			if(r)return r;
		}
		return 0;
	}
	if(wled->version!=5)return ENOTSUP;
	if(wled->cabc_disabled)return 0;
	offset=wled->config.mod_sel==WLED_MOD_A?WLED5_MOD_A_SOURCE:WLED5_MOD_B_SOURCE;
	value=enable?(uint8_t)wled->config.cabc_sel:0;
	if((r=wled_update(wled,wled->sink_base,offset,WLED5_MOD_SOURCE_MASK,value))!=0)return r;
	if(!wled->config.cabc_sel)wled->cabc_disabled=true;
	return 0;
}

static int wled_apply_locked(qcom_wled*wled,unsigned brightness){
	unsigned previous=wled->brightness;
	bool previous_enabled=wled->module_enabled;
	int r;
	if(brightness){
		if((r=wled_set_raw_brightness(wled,brightness))!=0||(r=wled_sync(wled))!=0)goto rollback;
	}
	if(!!brightness!=wled->module_enabled&&(r=wled_module_set(wled,!!brightness))!=0)goto rollback;
	wled->brightness=brightness;
	return 0;
rollback:
	if(previous){
		(void)wled_set_raw_brightness(wled,previous);
		(void)wled_sync(wled);
	}
	if(wled->module_enabled!=previous_enabled)(void)wled_module_set(wled,previous_enabled);
	wled->brightness=previous;
	return r;
}

static int wled_backlight_set(backlight_device*backlight,unsigned brightness){
	qcom_wled*wled=backlight?backlight->private:NULL;
	int r;
	if(unlikely(!wled||brightness>wled->max_brightness))return EINVAL;
	if((r=mutex_lock(&wled->lock))!=0)return r;
	r=wled_apply_locked(wled,brightness);
	mutex_unlock(&wled->lock);
	return r;
}

static int wled_backlight_get(backlight_device*backlight,unsigned*brightness){
	qcom_wled*wled=backlight?backlight->private:NULL;
	int r;
	if(unlikely(!wled||!brightness))return EINVAL;
	if((r=mutex_lock(&wled->lock))!=0)return r;
	*brightness=wled->brightness;
	mutex_unlock(&wled->lock);
	return 0;
}

const backlight_ops wled_backlight_ops={
	.set_brightness=wled_backlight_set,
	.get_brightness=wled_backlight_get,
};
