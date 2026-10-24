/* SPDX-License-Identifier: GPL-2.0-only */
/* Qualcomm PMIC WLED firmware properties and hardware setup. */

#define TAG "qcom-wled"
#include"qcom-wled.h"
#include<assert.h>
#include<errno.h>
#include<limits.h>
#include<stddef.h>
#include<libfdt.h>
#include<stdlib.h>
#include<string.h>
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
	if(of_is_compatible(&wled->dev->of,"qcom,qpnp-wled")){
		const uint8_t*strings=fdt_getprop(device_get_fdt(wled->dev),wled->dev->of.node,"qcom,led-strings-list",&count);
		if(!strings)return count==-FDT_ERR_NOTFOUND?0:EINVAL;
		if(count<1||count>(int)wled->max_string_count)return EINVAL;
		for(int i=0;i<count;i++){
			value=strings[i];
			if(value>=wled->max_string_count||used[value])return EINVAL;
			used[value]=true;
			wled->config.enabled_strings[i]=value;
		}
		wled->config.num_strings=count;
		return 0;
	}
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

static int wled_parse_downstream(qcom_wled*wled){
	wled_config*c=&wled->config;
	of_node*node=&wled->dev->of;
	char*mode=of_read_string(node,"qcom,dim-mode",NULL);
	c->downstream=true;
	c->dim_mode=1;
	if(mode){
		if(!strcmp(mode,"analog"))c->dim_mode=0;
		else if(!strcmp(mode,"hybrid"))c->dim_mode=2;
		else if(strcmp(mode,"digital")){
			free(mode);
			return EINVAL;
		}
		free(mode);
	}
	c->mod_freq=9600;
	c->hybrid_threshold=625;
	c->sync_delay=400;
	c->sync_write_delay=1000;
	struct{const char*name;uint32_t*value;}props[]={
		{"qcom,mod-freq-khz",&c->mod_freq},{"qcom,hyb-thres",&c->hybrid_threshold},
		{"qcom,sync-dly-us",&c->sync_delay},{"qcom,cons-sync-write-delay-us",&c->sync_write_delay},
	};
	for(unsigned i=0;i<ARRAY_SIZE(props);i++){
		uint32_t value;
		int r=of_read_u32(node,props[i].name,&value);
		if(r&&r!=-FDT_ERR_NOTFOUND)return EINVAL;
		if(!r)*props[i].value=value;
	}
	if(c->mod_freq!=1200&&c->mod_freq!=2400&&c->mod_freq!=9600&&c->mod_freq!=19200)return EINVAL;
	if(c->hybrid_threshold<78||c->hybrid_threshold>10000||c->sync_delay>1400||c->sync_delay%200||c->sync_write_delay>10000)return ERANGE;
	return 0;
}

int wled_parse_config(qcom_wled*wled){
	const wled_values*boost;
	const wled_values*ovp;
	const wled_values*current;
	uint32_t ctrl;
	uint32_t sink;
	bool downstream=of_is_compatible(&wled->dev->of,"qcom,qpnp-wled");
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
			if(of_read_u32_index(&wled->dev->of,"reg",downstream?2:1,&sink)!=0||sink>UINT16_MAX)return EINVAL;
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
	if((r=wled_option(wled,downstream?"qcom,ilim-ma":"qcom,current-boost-limit",&wled->config.boost_i_limit,boost))!=0)return r;
	if((r=wled_option(wled,downstream?"qcom,fs-curr-ua":(wled->version==3?"qcom,current-limit":"qcom,current-limit-microamp"),&wled->config.string_i_limit,current))!=0)return r;
	if((r=wled_option(wled,downstream?"qcom,ovp-mv":(wled->version==3?"qcom,ovp":"qcom,ovp-millivolt"),&wled->config.ovp,ovp))!=0)return r;
	if((r=wled_option(wled,downstream?"qcom,switch-freq-khz":"qcom,switching-freq",&wled->config.switch_freq,&values_switch))!=0)return r;
	if(wled->version==5){
		if((r=wled_option(wled,"qcom,modulator-sel",&wled->config.mod_sel,&values_modulator))!=0)return r;
		if((r=wled_option(wled,"qcom,cabc-sel",&wled->config.cabc_sel,&values_cabc))!=0)return r;
	}
	wled->config.cs_out_en=wled_property_present(wled,"qcom,cs-out");
	wled->config.ext_gen=wled_property_present(wled,"qcom,ext-gen");
	wled->config.cabc=wled_property_present(wled,downstream?"qcom,en-cabc":"qcom,cabc");
	wled->config.external_pfet=wled_property_present(wled,"qcom,external-pfet");
	wled->config.auto_detection_enabled=wled_property_present(wled,"qcom,auto-string-detection");
	if(downstream&&(r=wled_parse_downstream(wled))!=0)return r;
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
	if(wled->config.downstream){
		wled_config*c=&wled->config;
		uint8_t freq=c->mod_freq==1200?3:c->mod_freq==2400?2:c->mod_freq==9600?1:0;
		uint8_t mode=c->dim_mode==2?WLED4_DIM_HYB:c->dim_mode==1?WLED4_DIM_DIG:0;
		if((r=wled_write(wled,wled->sink_base,WLED4_SINK_MOD,
			(freq<<WLED4_MOD_FREQ_SHIFT)|(freq<<WLED4_ACC_CLK_FREQ_SHIFT)|mode))!=0)return r;
		if(c->dim_mode==2){
			uint8_t threshold=31U-__builtin_clz(c->hybrid_threshold/WLED4_HYB_THRES_MIN);
			if((r=wled_update(wled,wled->sink_base,WLED4_SINK_HYB_THRES,WLED4_HYB_THRES_MASK,threshold))!=0)return r;
		}
		if((r=wled_write(wled,wled->sink_base,WLED4_CTRL_SEC_ACCESS,WLED4_SEC_UNLOCK))!=0)return r;
		if((r=wled_write(wled,wled->sink_base,WLED4_SINK_TEST5,
			c->dim_mode==1?WLED4_SINK_TEST5_DIG:WLED4_SINK_TEST5_HYB))!=0)return r;
	}
	for(unsigned i=0;i<wled->config.num_strings;i++){
		unsigned string=wled->config.enabled_strings[i];
		if(wled->config.downstream){
			r=wled_update(wled,wled->sink_base,WLED4_STRING_SYNC_DLY(string),
				WLED4_SYNC_DLY_MASK,wled->config.sync_delay/WLED4_SYNC_DLY_STEP_US);
			if(r)return r;
		}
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
