/* SPDX-License-Identifier: GPL-2.0-only */
/* Qualcomm PMIC WLED firmware properties and hardware setup. */

#define TAG "qcom-wled"
#include"qcom-wled.h"
#include<assert.h>
#include<errno.h>
#include<limits.h>
#include<stddef.h>
#include<kernel/core/log.h>
#include<kernel/core/of.h>

typedef struct wled_values{
	const uint32_t*table;
	uint32_t(*fn)(uint32_t index);
	unsigned count;
}wled_values;

static uint32_t wled5_boost_value(uint32_t index){
	return 525U+index*175U;
}

static uint32_t wled5_ovp_value(uint32_t index){
	return 38500U-index*1500U;
}

static uint32_t wled_switch_value(uint32_t index){
	return 19200U/(2U*(1U+index));
}

static const uint32_t wled3_boost_values[]={105,385,525,805,980,1260,1400,1680};
static const uint32_t wled4_boost_values[]={105,280,450,620,970,1150,1300,1500};
static const uint32_t wled3_ovp_values[]={35,32,29,27};
static const uint32_t wled4_ovp_values[]={31100,29600,19600,18100};
static const uint32_t pmi8994_ovp_values[]={31000,29500,19400,17800};
static const uint32_t wled4_current_values[]={0,2500,5000,7500,10000,12500,15000,17500,20000,22500,25000,27500,30000};

static const wled_values values_wled3_boost={wled3_boost_values,NULL,ARRAY_SIZE(wled3_boost_values)};
static const wled_values values_wled4_boost={wled4_boost_values,NULL,ARRAY_SIZE(wled4_boost_values)};
static const wled_values values_wled5_boost={NULL,wled5_boost_value,8};
static const wled_values values_wled3_ovp={wled3_ovp_values,NULL,ARRAY_SIZE(wled3_ovp_values)};
static const wled_values values_wled4_ovp={wled4_ovp_values,NULL,ARRAY_SIZE(wled4_ovp_values)};
static const wled_values values_pmi8994_ovp={pmi8994_ovp_values,NULL,ARRAY_SIZE(pmi8994_ovp_values)};
static const wled_values values_wled5_ovp={NULL,wled5_ovp_value,16};
static const wled_values values_switch={NULL,wled_switch_value,16};
static const wled_values values_wled3_current={NULL,NULL,26};
static const wled_values values_wled4_current={wled4_current_values,NULL,ARRAY_SIZE(wled4_current_values)};
static const wled_values values_modulator={NULL,NULL,2};
static const wled_values values_cabc={NULL,NULL,4};

static uint32_t wled_value(const wled_values*values,unsigned index){
	if(!values||index>=values->count)return UINT32_MAX;
	if(values->fn)return values->fn(index);
	if(values->table)return values->table[index];
	return index;
}

static int wled_option(qcom_wled*wled,const char*property,uint32_t*target,const wled_values*values){
	uint32_t requested;
	if(!wled_property_present(wled,property))return 0;
	if(of_read_u32(&wled->dev->of,property,&requested)!=0)return EINVAL;
	for(unsigned i=0;i<values->count;i++)if(wled_value(values,i)==requested){
		*target=i;
		return 0;
	}
	dev_err(wled->dev,"invalid %s value %u",property,requested);
	return EINVAL;
}

static int wled_parse_strings(qcom_wled*wled){
	bool used[WLED_MAX_STRINGS]={false};
	uint32_t value;
	int count;
	if(wled_property_present(wled,"qcom,enabled-strings")){
		count=of_count_u32(&wled->dev->of,"qcom,enabled-strings");
		if(count<1||count>(int)wled->max_string_count)return EINVAL;
		for(int i=0;i<count;i++){
			if(of_read_u32_index(&wled->dev->of,"qcom,enabled-strings",i,&value)!=0)return EINVAL;
			if(value>=wled->max_string_count||used[value])return EINVAL;
			used[value]=true;
			wled->config.enabled_strings[i]=value;
		}
		wled->config.num_strings=(uint32_t)count;
	}
	if(wled_property_present(wled,"qcom,num-strings")){
		if(of_read_u32(&wled->dev->of,"qcom,num-strings",&value)!=0)return EINVAL;
		if(value<1||value>wled->max_string_count)return EINVAL;
		if(wled_property_present(wled,"qcom,enabled-strings")&&value>wled->config.num_strings)return EINVAL;
		wled->config.num_strings=value;
	}
	return 0;
}

int wled_parse_config(qcom_wled*wled){
	const wled_values*boost;
	const wled_values*ovp;
	const wled_values*current;
	uint32_t ctrl;
	uint32_t sink;
	int r;
	if(of_read_u32_index(&wled->dev->of,"reg",0,&ctrl)!=0||ctrl>UINT16_MAX)return EINVAL;
	wled->ctrl_base=(uint16_t)ctrl;
	switch(wled->version){
		case 3:
			wled->config=(wled_config){
				.boost_i_limit=3,
				.ovp=2,
				.switch_freq=5,
				.num_strings=3,
				.string_i_limit=20,
				.enabled_strings={0,1,2},
			};
			wled->max_string_count=3;
			wled->sink_base=wled->ctrl_base;
			boost=&values_wled3_boost;
			ovp=&values_wled3_ovp;
			current=&values_wled3_current;
			break;
		case 4:
			if(of_read_u32_index(&wled->dev->of,"reg",1,&sink)!=0||sink>UINT16_MAX)return EINVAL;
			wled->config=(wled_config){
				.boost_i_limit=4,
				.ovp=1,
				.switch_freq=11,
				.num_strings=4,
				.string_i_limit=10,
				.enabled_strings={0,1,2,3},
			};
			wled->max_string_count=4;
			wled->sink_base=(uint16_t)sink;
			boost=&values_wled4_boost;
			if(of_is_compatible(&wled->dev->of,"qcom,pmi8950-wled")||of_is_compatible(&wled->dev->of,"qcom,pmi8994-wled"))
				ovp=&values_pmi8994_ovp;
			else ovp=&values_wled4_ovp;
			current=&values_wled4_current;
			break;
		case 5:
			if(of_read_u32_index(&wled->dev->of,"reg",1,&sink)!=0||sink>UINT16_MAX)return EINVAL;
			wled->config=(wled_config){
				.boost_i_limit=5,
				.ovp=4,
				.switch_freq=11,
				.num_strings=4,
				.string_i_limit=10,
				.enabled_strings={0,1,2,3},
			};
			wled->max_string_count=4;
			wled->sink_base=(uint16_t)sink;
			boost=&values_wled5_boost;
			ovp=&values_wled5_ovp;
			current=&values_wled4_current;
			break;
		default:return EINVAL;
	}
	if((r=wled_option(wled,"qcom,current-boost-limit",&wled->config.boost_i_limit,boost))!=0)return r;
	if((r=wled_option(wled,wled->version==3?"qcom,current-limit":"qcom,current-limit-microamp",&wled->config.string_i_limit,current))!=0)return r;
	if((r=wled_option(wled,wled->version==3?"qcom,ovp":"qcom,ovp-millivolt",&wled->config.ovp,ovp))!=0)return r;
	if((r=wled_option(wled,"qcom,switching-freq",&wled->config.switch_freq,&values_switch))!=0)return r;
	if(wled->version==5){
		if((r=wled_option(wled,"qcom,modulator-sel",&wled->config.mod_sel,&values_modulator))!=0)return r;
		if((r=wled_option(wled,"qcom,cabc-sel",&wled->config.cabc_sel,&values_cabc))!=0)return r;
	}
	wled->config.cs_out_en=wled_property_present(wled,"qcom,cs-out");
	wled->config.ext_gen=wled_property_present(wled,"qcom,ext-gen");
	wled->config.cabc=wled_property_present(wled,"qcom,cabc");
	wled->config.external_pfet=wled_property_present(wled,"qcom,external-pfet");
	wled->config.auto_detection_enabled=wled_property_present(wled,"qcom,auto-string-detection");
	return wled_parse_strings(wled);
}

static int wled_setup_common(qcom_wled*wled,uint8_t ovp_mask){
	int r;
	if((r=wled_update(wled,wled->ctrl_base,WLED_CTRL_OVP,ovp_mask,(uint8_t)wled->config.ovp))!=0)return r;
	r=wled_update(wled,wled->ctrl_base,WLED_CTRL_BOOST_ILIMIT,WLED_BOOST_ILIMIT_MASK,(uint8_t)wled->config.boost_i_limit);
	if(r)return r;
	return wled_update(wled,wled->ctrl_base,WLED_CTRL_SWITCH_FREQ,WLED_SWITCH_FREQ_MASK,(uint8_t)wled->config.switch_freq);
}

static int wled3_setup(qcom_wled*wled){
	uint8_t sinks=0;
	int r;
	if((r=wled_setup_common(wled,WLED34_OVP_MASK))!=0)return r;
	for(unsigned i=0;i<wled->config.num_strings;i++){
		unsigned string=wled->config.enabled_strings[i];
		r=wled_update(wled,wled->ctrl_base,WLED3_STRING_MOD_ENABLE(string),WLED3_STRING_MOD_MASK,WLED3_STRING_MOD_MASK);
		if(r)return r;
		if(wled->config.ext_gen){
			r=wled_update(wled,wled->ctrl_base,WLED3_STRING_MOD_SOURCE(string),WLED3_STRING_MOD_SOURCE_MASK,WLED3_STRING_MOD_SOURCE_EXTERNAL);
			if(r)return r;
		}
		r=wled_update(wled,wled->ctrl_base,WLED3_STRING_FULL_SCALE(string),WLED3_STRING_FULL_SCALE_MASK,(uint8_t)wled->config.string_i_limit);
		if(r)return r;
		r=wled_update(wled,wled->ctrl_base,WLED3_STRING_CABC(string),WLED3_STRING_CABC_MASK,wled->config.cabc?WLED3_STRING_CABC_MASK:0);
		if(r)return r;
		sinks|=(uint8_t)BIT(WLED3_SINK_CURRENT_SHIFT+string);
	}
	return wled_update(wled,wled->ctrl_base,WLED3_SINK_CURRENT,WLED3_SINK_CURRENT_MASK,sinks);
}

static int wled4_setup(qcom_wled*wled){
	uint8_t sinks=0;
	int r;
	if((r=wled_setup_common(wled,WLED34_OVP_MASK))!=0)return r;
	if(wled->config.external_pfet){
		if((r=wled_write(wled,wled->ctrl_base,WLED4_CTRL_SEC_ACCESS,WLED4_SEC_UNLOCK))!=0)return r;
		if((r=wled_write(wled,wled->ctrl_base,WLED4_CTRL_TEST1,WLED4_EXTERNAL_PFET))!=0)return r;
	}
	if((r=wled_update(wled,wled->sink_base,WLED4_SINK_CURRENT,WLED4_SINK_CURRENT_MASK,0))!=0)return r;
	if((r=wled_update(wled,wled->ctrl_base,WLED_CTRL_MODULE_ENABLE,WLED_MODULE_ENABLE,0))!=0)return r;
	for(unsigned i=0;i<wled->config.num_strings;i++){
		unsigned string=wled->config.enabled_strings[i];
		r=wled_update(wled,wled->sink_base,WLED4_STRING_MOD_ENABLE(string),WLED4_STRING_MOD_MASK,WLED4_STRING_MOD_MASK);
		if(r)return r;
		r=wled_update(wled,wled->sink_base,WLED4_STRING_FULL_SCALE(string),WLED4_STRING_FULL_SCALE_MASK,(uint8_t)wled->config.string_i_limit);
		if(r)return r;
		sinks|=(uint8_t)BIT(WLED4_SINK_CURRENT_SHIFT+string);
	}
	if((r=wled_cabc_set(wled,wled->config.cabc))!=0)return r;
	if((r=wled_update(wled,wled->sink_base,WLED4_SINK_CURRENT,WLED4_SINK_CURRENT_MASK,sinks))!=0)return r;
	return wled_sync(wled);
}

static int wled5_setup(qcom_wled*wled){
	uint16_t offset;
	uint8_t sinks=0;
	uint8_t value;
	int r;
	if((r=wled_setup_common(wled,WLED5_OVP_MASK))!=0)return r;
	for(unsigned i=0;i<wled->config.num_strings;i++){
		unsigned string=wled->config.enabled_strings[i];
		r=wled_update(wled,wled->sink_base,WLED4_STRING_FULL_SCALE(string),WLED4_STRING_FULL_SCALE_MASK,(uint8_t)wled->config.string_i_limit);
		if(r)return r;
		r=wled_update(wled,wled->sink_base,WLED5_STRING_SOURCE(string),WLED5_STRING_SOURCE_MASK,(uint8_t)wled->config.mod_sel);
		if(r)return r;
		sinks|=(uint8_t)BIT(WLED4_SINK_CURRENT_SHIFT+string);
	}
	if((r=wled_cabc_set(wled,wled->config.cabc_sel!=0))!=0)return r;
	value=wled->config.mod_sel==WLED_MOD_A?WLED5_MOD_ENABLE_MASK:0;
	if((r=wled_update(wled,wled->sink_base,WLED5_MOD_A_ENABLE,WLED5_MOD_ENABLE_MASK,value))!=0)return r;
	value=wled->config.mod_sel==WLED_MOD_B?WLED5_MOD_ENABLE_MASK:0;
	if((r=wled_update(wled,wled->sink_base,WLED5_MOD_B_ENABLE,WLED5_MOD_ENABLE_MASK,value))!=0)return r;
	offset=wled->config.mod_sel==WLED_MOD_A?WLED5_MOD_A_WIDTH:WLED5_MOD_B_WIDTH;
	value=wled->max_brightness==WLED5_BRIGHTNESS_MAX_15BIT?WLED5_WIDTH_15BIT:WLED5_WIDTH_12BIT;
	if((r=wled_write(wled,wled->sink_base,offset,value))!=0)return r;
	if((r=wled_update(wled,wled->sink_base,WLED4_SINK_CURRENT,WLED4_SINK_CURRENT_MASK,sinks))!=0)return r;
	return wled_sync(wled);
}

int wled_setup(qcom_wled*wled){
	switch(wled->version){
		case 3:return wled3_setup(wled);
		case 4:return wled4_setup(wled);
		case 5:return wled5_setup(wled);
		default:return EINVAL;
	}
}
