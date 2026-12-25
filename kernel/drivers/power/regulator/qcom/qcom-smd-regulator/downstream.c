/*
 * Copyright (C) 2026 BigfootACA <bigfoot@classfun.cn>
 * SPDX-License-Identifier: LGPL-3.0-or-later
 *
 * Downstream RPM-SMD resource and voter regulators, adapted from Linux
 * drivers/regulator/rpm-smd-regulator.c.
 */

#define TAG "qcom-smd-regulator-downstream"
#include<defines.h>
#include<errno.h>
#include<limits.h>
#include<stdint.h>
#include<stddef.h>
#include<stdbool.h>
#include<stdlib.h>
#include<string.h>
#include<libfdt.h>
#include<kernel/core/of.h>
#include<kernel/core/log.h>
#include<kernel/core/initdata.h>
#include<kernel/core/driver.h>
#include<kernel/power/regulator.h>
#include<kernel/soc/qcom/smd-rpm.h>
#include"../../../../soc/qcom/smd-rpm/smd-rpm.h"
#include"downstream.h"

#define SMD_DS_MAX_UV 8191000U

#define SMD_DS_BIT(_type) (1U<<(_type))

static const smd_ds_param_info smd_ds_params[SMD_DS_MAX_PARAMS]={
	[SMD_DS_ENABLE]={"swen","qcom,init-enable",0,1,
		SMD_DS_BIT(SMD_DS_TYPE_LDO)|SMD_DS_BIT(SMD_DS_TYPE_SMPS)|
		SMD_DS_BIT(SMD_DS_TYPE_VS)|SMD_DS_BIT(SMD_DS_TYPE_NCP)|
		SMD_DS_BIT(SMD_DS_TYPE_BOB),SMD_DS_AGG_MAX},
	[SMD_DS_VOLTAGE]={"uv","qcom,init-voltage",0,0x7FFFFFFU,
		SMD_DS_BIT(SMD_DS_TYPE_LDO)|SMD_DS_BIT(SMD_DS_TYPE_SMPS)|
		SMD_DS_BIT(SMD_DS_TYPE_NCP)|SMD_DS_BIT(SMD_DS_TYPE_BOB),
		SMD_DS_AGG_MAX},
	[SMD_DS_CURRENT]={"ma","qcom,init-current",0,0x1FFFU,
		SMD_DS_BIT(SMD_DS_TYPE_SMPS),SMD_DS_AGG_SUM},
	[SMD_DS_MODE_LDO]={"lsmd","qcom,init-ldo-mode",0,4,
		SMD_DS_BIT(SMD_DS_TYPE_LDO),SMD_DS_AGG_MAX},
	[SMD_DS_MODE_SMPS]={"ssmd","qcom,init-smps-mode",0,2,
		SMD_DS_BIT(SMD_DS_TYPE_SMPS),SMD_DS_AGG_MAX},
	[SMD_DS_PIN_CTRL_ENABLE]={"pcen","qcom,init-pin-ctrl-enable",0,0xFU,
		SMD_DS_BIT(SMD_DS_TYPE_LDO)|SMD_DS_BIT(SMD_DS_TYPE_SMPS)|
		SMD_DS_BIT(SMD_DS_TYPE_VS),SMD_DS_AGG_OR},
	[SMD_DS_PIN_CTRL_MODE]={"pcmd","qcom,init-pin-ctrl-mode",0,0x1FU,
		SMD_DS_BIT(SMD_DS_TYPE_SMPS)|SMD_DS_BIT(SMD_DS_TYPE_VS),
		SMD_DS_AGG_OR},
	[SMD_DS_FREQUENCY]={"freq","qcom,init-frequency",0,31,
		SMD_DS_BIT(SMD_DS_TYPE_SMPS)|SMD_DS_BIT(SMD_DS_TYPE_NCP),
		SMD_DS_AGG_MIN},
	[SMD_DS_HEAD_ROOM]={"hr","qcom,init-head-room",0,0x7FFFFFFFU,
		SMD_DS_BIT(SMD_DS_TYPE_NCP),SMD_DS_AGG_MAX},
	[SMD_DS_QUIET_MODE]={"qm","qcom,init-quiet-mode",0,2,
		SMD_DS_BIT(SMD_DS_TYPE_SMPS),SMD_DS_AGG_MAX},
	[SMD_DS_FREQ_REASON]={"resn","qcom,init-freq-reason",0,8,
		SMD_DS_BIT(SMD_DS_TYPE_SMPS)|SMD_DS_BIT(SMD_DS_TYPE_NCP),
		SMD_DS_AGG_MAX},
	[SMD_DS_CORNER]={"corn","qcom,init-voltage-corner",0,6,
		SMD_DS_BIT(SMD_DS_TYPE_SMPS),SMD_DS_AGG_MAX},
	[SMD_DS_BYPASS]={"bypa","qcom,init-disallow-bypass",0,1,0,
		SMD_DS_AGG_MAX},
	[SMD_DS_FLOOR_CORNER]={"vfc","qcom,init-voltage-floor-corner",0,6,
		SMD_DS_BIT(SMD_DS_TYPE_SMPS),SMD_DS_AGG_MAX},
	[SMD_DS_LEVEL]={"vlvl","qcom,init-voltage-level",0,0xFFFFU,
		SMD_DS_BIT(SMD_DS_TYPE_SMPS),SMD_DS_AGG_MAX},
	[SMD_DS_FLOOR_LEVEL]={"vfl","qcom,init-voltage-floor-level",0,0xFFFFU,
		SMD_DS_BIT(SMD_DS_TYPE_SMPS),SMD_DS_AGG_MAX},
	[SMD_DS_MODE_BOB]={"bobm","qcom,init-bob-mode",0,4,
		SMD_DS_BIT(SMD_DS_TYPE_BOB),SMD_DS_AGG_MAX},
	[SMD_DS_PIN_CTRL_VOLTAGE1]={"pcv1","qcom,init-pin-ctrl-voltage1",0,
		0x7FFFFFFU,SMD_DS_BIT(SMD_DS_TYPE_BOB),SMD_DS_AGG_MAX},
	[SMD_DS_PIN_CTRL_VOLTAGE2]={"pcv2","qcom,init-pin-ctrl-voltage2",0,
		0x7FFFFFFU,SMD_DS_BIT(SMD_DS_TYPE_BOB),SMD_DS_AGG_MAX},
	[SMD_DS_PIN_CTRL_VOLTAGE3]={"pcv3","qcom,init-pin-ctrl-voltage3",0,
		0x7FFFFFFU,SMD_DS_BIT(SMD_DS_TYPE_BOB),SMD_DS_AGG_MAX},
};

typedef struct __attribute__((packed)) smd_ds_kvp{
	uint32_t key;
	uint32_t nbytes;
	uint32_t value;
}smd_ds_kvp;

static uint32_t smd_ds_key(const char*name){
	uint32_t key=0;
	size_t length=name?strlen(name):0;
	if(length>sizeof(key))length=sizeof(key);
	for(size_t i=0;i<length;i++)
		key|=(uint32_t)(uint8_t)name[i]<<(i*8U);
	return key;
}

static void smd_ds_put32(uint8_t*data,uint32_t value){
#if __BYTE_ORDER__==__ORDER_BIG_ENDIAN__
	value=__builtin_bswap32(value);
#endif
	memcpy(data,&value,sizeof(value));
}

static bool smd_ds_supports(smd_ds_regulator_type type,unsigned int param){
	if(type>=SMD_DS_TYPE_MAX||param>=SMD_DS_MAX_PARAMS)return false;
	return !!(smd_ds_params[param].type_mask&SMD_DS_BIT(type));
}

static const smd_ds_mode smd_ds_ldo5_modes[SMD_DS_MAX_MODES]={
	[SMD_DS_MODE_PASS]={SMD_DS_MODE_PASS,0,REGULATOR_MODE_INVALID,0},
	[SMD_DS_MODE_RET]={SMD_DS_MODE_RET,3,REGULATOR_MODE_STANDBY,0},
	[SMD_DS_MODE_LPM]={SMD_DS_MODE_LPM,4,REGULATOR_MODE_IDLE,0},
	[SMD_DS_MODE_AUTO]={SMD_DS_MODE_AUTO,0,REGULATOR_MODE_INVALID,0},
	[SMD_DS_MODE_HPM]={SMD_DS_MODE_HPM,7,REGULATOR_MODE_NORMAL,0},
};

static const smd_ds_mode smd_ds_ldo4_modes[SMD_DS_MAX_MODES]={
	[SMD_DS_MODE_PASS]={SMD_DS_MODE_PASS,0,REGULATOR_MODE_INVALID,0},
	[SMD_DS_MODE_RET]={SMD_DS_MODE_RET,0,REGULATOR_MODE_INVALID,0},
	[SMD_DS_MODE_LPM]={SMD_DS_MODE_LPM,0,REGULATOR_MODE_IDLE,0},
	[SMD_DS_MODE_AUTO]={SMD_DS_MODE_AUTO,0,REGULATOR_MODE_INVALID,0},
	[SMD_DS_MODE_HPM]={SMD_DS_MODE_HPM,1,REGULATOR_MODE_NORMAL,0},
};

static const smd_ds_mode smd_ds_bob4_modes[SMD_DS_MAX_MODES]={
	[SMD_DS_MODE_PASS]={SMD_DS_MODE_PASS,0,REGULATOR_MODE_STANDBY,0},
	[SMD_DS_MODE_RET]={SMD_DS_MODE_RET,0,REGULATOR_MODE_INVALID,0},
	[SMD_DS_MODE_LPM]={SMD_DS_MODE_LPM,1,REGULATOR_MODE_IDLE,0},
	[SMD_DS_MODE_AUTO]={SMD_DS_MODE_AUTO,2,REGULATOR_MODE_NORMAL,0},
	[SMD_DS_MODE_HPM]={SMD_DS_MODE_HPM,3,REGULATOR_MODE_FAST,0},
};

static const smd_ds_mode smd_ds_bob5_modes[SMD_DS_MAX_MODES]={
	[SMD_DS_MODE_PASS]={SMD_DS_MODE_PASS,2,REGULATOR_MODE_STANDBY,0},
	[SMD_DS_MODE_RET]={SMD_DS_MODE_RET,0,REGULATOR_MODE_INVALID,0},
	[SMD_DS_MODE_LPM]={SMD_DS_MODE_LPM,4,REGULATOR_MODE_IDLE,0},
	[SMD_DS_MODE_AUTO]={SMD_DS_MODE_AUTO,6,REGULATOR_MODE_NORMAL,0},
	[SMD_DS_MODE_HPM]={SMD_DS_MODE_HPM,7,REGULATOR_MODE_FAST,0},
};

static const smd_ds_mode*smd_ds_mode_table(smd_ds_hw_type hw){
	switch(hw){
		case SMD_DS_HW_PMIC4_LDO:return smd_ds_ldo4_modes;
		case SMD_DS_HW_PMIC5_LDO:return smd_ds_ldo5_modes;
		case SMD_DS_HW_PMIC4_BOB:return smd_ds_bob4_modes;
		case SMD_DS_HW_PMIC5_BOB:return smd_ds_bob5_modes;
		default:return NULL;
	}
}

static int smd_ds_hw_mode_from_framework(
	smd_ds_hw_type hw,unsigned int mode,uint32_t*hardware
){
	const smd_ds_mode*table=smd_ds_mode_table(hw);
	if(!table)return EINVAL;
	for(unsigned int i=0;i<SMD_DS_MAX_MODES;i++){
		if(table[i].framework==REGULATOR_MODE_INVALID)continue;
		if(table[i].framework!=mode)continue;
		*hardware=table[i].hardware;
		return 0;
	}
	return EINVAL;
}

static int smd_ds_hw_mode_from_generic(
	smd_ds_hw_type hw,uint32_t generic,uint32_t*hardware
){
	const smd_ds_mode*table=smd_ds_mode_table(hw);
	if(!table||generic>=SMD_DS_MAX_MODES)return EINVAL;
	if(table[generic].framework==REGULATOR_MODE_INVALID)return EINVAL;
	*hardware=table[generic].hardware;
	return 0;
}

static unsigned int smd_ds_framework_from_hw(
	smd_ds_hw_type hw,uint32_t hardware
){
	const smd_ds_mode*table=smd_ds_mode_table(hw);
	if(table)
		for(unsigned int i=0;i<SMD_DS_MAX_MODES;i++)
			if(table[i].framework!=REGULATOR_MODE_INVALID&&
			   table[i].hardware==hardware)
				return table[i].framework;
	return REGULATOR_MODE_IDLE;
}

static bool smd_ds_param_valid(smd_ds_voter*voter,unsigned int param){
	return !!(voter->valid&(1U<<param));
}

static uint32_t smd_ds_aggregate(
	smd_ds_resource*res,bool sleep,uint32_t*param,uint32_t*valid
){
	uint32_t enabled=0;
	memzero(param,sizeof(uint32_t)*SMD_DS_MAX_PARAMS);
	*valid=0;
	for(unsigned int v=0;v<res->count;v++){
		smd_ds_voter*voter=res->voters[v];
		if(!(sleep?voter->set_sleep:voter->set_active))continue;
		for(unsigned int i=0;i<SMD_DS_MAX_PARAMS;i++){
			uint32_t value;
			if(!smd_ds_param_valid(voter,i))continue;
			value=voter->param[i];
			if(!(*valid&(1U<<i))){
				param[i]=value;
				*valid|=1U<<i;
				continue;
			}
			switch(smd_ds_params[i].aggregation){
				case SMD_DS_AGG_MAX:
					if(value>param[i])param[i]=value;
					break;
				case SMD_DS_AGG_MIN:
					if(value<param[i])param[i]=value;
					break;
				case SMD_DS_AGG_SUM:
					param[i]+=value;
					break;
				case SMD_DS_AGG_OR:
					param[i]|=value;
					break;
			}
		}
	}
	if(*valid&(1U<<SMD_DS_ENABLE))enabled=param[SMD_DS_ENABLE];
	return enabled;
}

static bool smd_ds_sleep_differs(
	const uint32_t*active,uint32_t active_valid,
	const uint32_t*sleep,uint32_t sleep_valid
){
	for(unsigned int i=0;i<SMD_DS_MAX_PARAMS;i++){
		if(!(sleep_valid&(1U<<i)))continue;
		if(!(active_valid&(1U<<i))||active[i]!=sleep[i])return true;
	}
	return false;
}

static int smd_ds_send_state(
	smd_ds_resource*res,bool sleep,const uint32_t*param,uint32_t valid
){
	smd_ds_kvp kvps[SMD_DS_MAX_PARAMS];
	uint32_t*sent=sleep?res->sent_sleep:res->sent_active;
	uint32_t*sent_valid=sleep?&res->sent_sleep_valid:&res->sent_active_valid;
	bool enabled=!!(valid&(1U<<SMD_DS_ENABLE))&&!!param[SMD_DS_ENABLE];
	bool always_voltage=false,always_current=false;
	size_t count=0;
	int r;

	for(unsigned int v=0;v<res->count;v++){
		always_voltage=always_voltage||res->voters[v]->always_send_voltage;
		always_current=always_current||res->voters[v]->always_send_current;
	}
	for(unsigned int i=0;i<SMD_DS_MAX_PARAMS;i++){
		if(!(valid&(1U<<i)))continue;
		if((*sent_valid&(1U<<i))&&sent[i]==param[i])continue;
		if(i==SMD_DS_VOLTAGE&&!enabled&&!always_voltage)continue;
		if(i==SMD_DS_CURRENT&&!enabled&&!always_current)continue;
		if(count>=ARRAY_SIZE(kvps))return E2BIG;
		kvps[count++]=(smd_ds_kvp){
			.key=smd_ds_key(smd_ds_params[i].name),
			.nbytes=sizeof(uint32_t),
			.value=param[i],
		};
	}
	if(!count)return 0;
	for(size_t i=0;i<count;i++){
		smd_ds_put32((uint8_t*)&kvps[i].key,kvps[i].key);
		smd_ds_put32((uint8_t*)&kvps[i].nbytes,kvps[i].nbytes);
		smd_ds_put32((uint8_t*)&kvps[i].value,kvps[i].value);
	}
	r=qcom_rpm_smd_write(res->rpm,
		sleep?QCOM_SMD_RPM_SLEEP_STATE:QCOM_SMD_RPM_ACTIVE_STATE,
		res->resource_type,res->resource_id,kvps,sizeof(*kvps)*count);
	if(r)return r;
	*sent_valid|=valid;
	for(unsigned int i=0;i<SMD_DS_MAX_PARAMS;i++){
		if(!(valid&(1U<<i)))continue;
		if(i==SMD_DS_VOLTAGE&&!enabled&&!always_voltage)continue;
		if(i==SMD_DS_CURRENT&&!enabled&&!always_current)continue;
		sent[i]=param[i];
	}
	return 0;
}

static int smd_ds_update(smd_ds_voter*voter){
	smd_ds_resource*res=voter->res;
	uint32_t active[SMD_DS_MAX_PARAMS],sleep[SMD_DS_MAX_PARAMS];
	uint32_t active_valid,sleep_valid;
	int r;

	smd_ds_aggregate(res,false,active,&active_valid);
	smd_ds_aggregate(res,true,sleep,&sleep_valid);
	if((r=smd_ds_send_state(res,false,active,active_valid)))return r;
	if(res->sleep_sent||smd_ds_sleep_differs(
	   active,active_valid,sleep,sleep_valid)){
		if((r=smd_ds_send_state(res,true,sleep,sleep_valid)))return r;
		res->sleep_sent=true;
	}
	return 0;
}

static int smd_ds_enable(regulator_dev*rdev){
	smd_ds_voter*voter=regulator_get_drvdata(rdev);
	unsigned int index;
	uint32_t old,old_valid;
	int r;

	if(unlikely(!voter))return EINVAL;
	index=voter->use_pin_ctrl?SMD_DS_PIN_CTRL_ENABLE:SMD_DS_ENABLE;
	mutex_lock_uninterruptible(&voter->res->lock);
	old=voter->param[index];
	old_valid=voter->valid;
	voter->param[index]=voter->use_pin_ctrl?voter->pin_ctrl_mask[1]:1;
	voter->valid|=1U<<index;
	voter->enabled=true;
	if((r=smd_ds_update(voter))){
		voter->param[index]=old;
		voter->valid=old_valid;
		voter->enabled=false;
	}
	mutex_unlock(&voter->res->lock);
	return r;
}

static int smd_ds_disable(regulator_dev*rdev){
	smd_ds_voter*voter=regulator_get_drvdata(rdev);
	unsigned int index;
	uint32_t old,old_valid;
	int r;

	if(unlikely(!voter))return EINVAL;
	index=voter->use_pin_ctrl?SMD_DS_PIN_CTRL_ENABLE:SMD_DS_ENABLE;
	mutex_lock_uninterruptible(&voter->res->lock);
	old=voter->param[index];
	old_valid=voter->valid;
	voter->param[index]=voter->use_pin_ctrl?voter->pin_ctrl_mask[0]:0;
	voter->valid|=1U<<index;
	voter->enabled=false;
	if((r=smd_ds_update(voter))){
		voter->param[index]=old;
		voter->valid=old_valid;
		voter->enabled=true;
	}
	mutex_unlock(&voter->res->lock);
	return r;
}

static int smd_ds_is_enabled(regulator_dev*rdev){
	smd_ds_voter*voter=regulator_get_drvdata(rdev);
	unsigned int index;
	if(unlikely(!voter))return -EINVAL;
	index=voter->use_pin_ctrl?SMD_DS_PIN_CTRL_ENABLE:SMD_DS_ENABLE;
	if(!smd_ds_param_valid(voter,index))return 0;
	return voter->param[index]==
		(voter->use_pin_ctrl?voter->pin_ctrl_mask[1]:1U);
}

static int smd_ds_list_voltage(regulator_dev*rdev,unsigned selector){
	(void)rdev;
	if(selector>SMD_DS_MAX_UV/1000U)return -EINVAL;
	return (int)(selector*1000U);
}

static int smd_ds_get_voltage_sel(regulator_dev*rdev){
	smd_ds_voter*voter=regulator_get_drvdata(rdev);
	if(unlikely(!voter))return -EINVAL;
	if(!smd_ds_param_valid(voter,voter->voltage_index))return 0;
	if(voter->param[voter->voltage_index]>SMD_DS_MAX_UV)return -ERANGE;
	return (int)((voter->param[voter->voltage_index]+999U)/1000U);
}

static int smd_ds_set_voltage_sel(regulator_dev*rdev,unsigned selector){
	smd_ds_voter*voter=regulator_get_drvdata(rdev);
	unsigned int index;
	uint32_t old,old_valid;
	bool old_enabled;
	int r;

	if(unlikely(!voter))return EINVAL;
	if(selector>SMD_DS_MAX_UV/1000U)return EINVAL;
	index=voter->voltage_index;
	mutex_lock_uninterruptible(&voter->res->lock);
	old=voter->param[index];
	old_valid=voter->valid;
	old_enabled=voter->enabled;
	voter->param[index]=selector*1000U;
	voter->valid|=1U<<index;
	if((r=smd_ds_update(voter))){
		voter->param[index]=old;
		voter->valid=old_valid;
		voter->enabled=old_enabled;
	}
	mutex_unlock(&voter->res->lock);
	return r;
}

static int smd_ds_set_load(regulator_dev*rdev,int load_uA){
	smd_ds_voter*voter=regulator_get_drvdata(rdev);
	smd_ds_resource*res;
	unsigned long total;
	uint32_t old,old_valid,hardware;
	unsigned int index;
	int r;

	if(unlikely(!voter)||load_uA<0)return EINVAL;
	res=voter->res;
	total=(unsigned long)load_uA+voter->system_load;
	if(res->type!=SMD_DS_TYPE_SMPS){
		if(res->type==SMD_DS_TYPE_BOB&&!voter->mode_count)return ENOTSUP;
		if(res->type!=SMD_DS_TYPE_LDO&&res->type!=SMD_DS_TYPE_BOB)
			return ENOTSUP;
		if(voter->mode_count){
			unsigned int i=voter->mode_count-1;
			while(i>0&&voter->modes[i].min_load_uA>total)i--;
			hardware=voter->modes[i].hardware;
		}else if(smd_ds_hw_mode_from_framework(res->hw_type,
		   total>=res->hpm_min_load?REGULATOR_MODE_NORMAL:
		   REGULATOR_MODE_IDLE,&hardware))return ENOTSUP;
		index=voter->mode_index;
		mutex_lock_uninterruptible(&res->lock);
		old=voter->param[index];
		old_valid=voter->valid;
		voter->param[index]=hardware;
		voter->valid|=1U<<index;
		if((r=smd_ds_update(voter))){
			voter->param[index]=old;
			voter->valid=old_valid;
		}
		mutex_unlock(&res->lock);
		return r;
	}
	if(total/1000UL>0x1FFFU)total=0x1FFFUL*1000UL;
	mutex_lock_uninterruptible(&res->lock);
	old=voter->param[SMD_DS_CURRENT];
	old_valid=voter->valid;
	voter->param[SMD_DS_CURRENT]=(uint32_t)(total/1000UL);
	voter->valid|=1U<<SMD_DS_CURRENT;
	if((r=smd_ds_update(voter))){
		voter->param[SMD_DS_CURRENT]=old;
		voter->valid=old_valid;
	}
	mutex_unlock(&res->lock);
	return r;
}

static int smd_ds_set_mode(regulator_dev*rdev,unsigned int mode){
	smd_ds_voter*voter=regulator_get_drvdata(rdev);
	smd_ds_resource*res;
	unsigned int index;
	uint32_t hardware,old,old_valid;
	bool old_enabled;
	int r;

	if(unlikely(!voter))return EINVAL;
	res=voter->res;
	index=voter->mode_index;
	if(res->type==SMD_DS_TYPE_SMPS){
		/* SMPS modes are expressed through the current vote. */
		uint32_t limit;
		if(mode!=REGULATOR_MODE_NORMAL&&mode!=REGULATOR_MODE_IDLE)
			return EINVAL;
		limit=mode==REGULATOR_MODE_NORMAL?
			(res->hpm_min_load+999U)/1000U:
			(res->hpm_min_load>1000U?
			 (res->hpm_min_load-1000U)/1000U:0U);
		mutex_lock_uninterruptible(&res->lock);
		old=voter->param[SMD_DS_CURRENT];
		old_valid=voter->valid;
		voter->param[SMD_DS_CURRENT]=limit;
		voter->valid|=1U<<SMD_DS_CURRENT;
		if((r=smd_ds_update(voter))){
			voter->param[SMD_DS_CURRENT]=old;
			voter->valid=old_valid;
		}
		mutex_unlock(&res->lock);
		return r;
	}
	if((r=smd_ds_hw_mode_from_framework(res->hw_type,mode,&hardware)))
		return r;
	mutex_lock_uninterruptible(&res->lock);
	old=voter->param[index];
	old_valid=voter->valid;
	old_enabled=voter->enabled;
	voter->param[index]=hardware;
	voter->valid|=1U<<index;
	if((r=smd_ds_update(voter))){
		voter->param[index]=old;
		voter->valid=old_valid;
		voter->enabled=old_enabled;
	}
	mutex_unlock(&res->lock);
	return r;
}

static unsigned int smd_ds_get_mode(regulator_dev*rdev){
	smd_ds_voter*voter=regulator_get_drvdata(rdev);
	smd_ds_resource*res;
	if(unlikely(!voter))return REGULATOR_MODE_INVALID;
	res=voter->res;
	if(res->type==SMD_DS_TYPE_SMPS){
		uint32_t current=smd_ds_param_valid(voter,SMD_DS_CURRENT)?
			voter->param[SMD_DS_CURRENT]:0;
		return current*1000U>=res->hpm_min_load?
			REGULATOR_MODE_NORMAL:REGULATOR_MODE_IDLE;
	}
	if(!smd_ds_param_valid(voter,voter->mode_index))
		return REGULATOR_MODE_IDLE;
	return smd_ds_framework_from_hw(
		res->hw_type,voter->param[voter->mode_index]
	);
}

const regulator_ops smd_ds_ldo_ops={
	.enable=smd_ds_enable,
	.disable=smd_ds_disable,
	.is_enabled=smd_ds_is_enabled,
	.list_voltage=smd_ds_list_voltage,
	.get_voltage_sel=smd_ds_get_voltage_sel,
	.set_voltage_sel=smd_ds_set_voltage_sel,
	.set_load=smd_ds_set_load,
	.set_mode=smd_ds_set_mode,
	.get_mode=smd_ds_get_mode,
};

const regulator_ops smd_ds_smps_ops={
	.enable=smd_ds_enable,
	.disable=smd_ds_disable,
	.is_enabled=smd_ds_is_enabled,
	.list_voltage=smd_ds_list_voltage,
	.get_voltage_sel=smd_ds_get_voltage_sel,
	.set_voltage_sel=smd_ds_set_voltage_sel,
	.set_load=smd_ds_set_load,
	.set_mode=smd_ds_set_mode,
	.get_mode=smd_ds_get_mode,
};

const regulator_ops smd_ds_switch_ops={
	.enable=smd_ds_enable,
	.disable=smd_ds_disable,
	.is_enabled=smd_ds_is_enabled,
};

const regulator_ops smd_ds_ncp_ops={
	.enable=smd_ds_enable,
	.disable=smd_ds_disable,
	.is_enabled=smd_ds_is_enabled,
	.list_voltage=smd_ds_list_voltage,
	.get_voltage_sel=smd_ds_get_voltage_sel,
	.set_voltage_sel=smd_ds_set_voltage_sel,
};

const regulator_ops smd_ds_bob_ops={
	.enable=smd_ds_enable,
	.disable=smd_ds_disable,
	.is_enabled=smd_ds_is_enabled,
	.list_voltage=smd_ds_list_voltage,
	.get_voltage_sel=smd_ds_get_voltage_sel,
	.set_voltage_sel=smd_ds_set_voltage_sel,
	.set_load=smd_ds_set_load,
	.set_mode=smd_ds_set_mode,
	.get_mode=smd_ds_get_mode,
};

static const regulator_ops*smd_ds_ops(smd_ds_regulator_type type){
	switch(type){
		case SMD_DS_TYPE_LDO:return &smd_ds_ldo_ops;
		case SMD_DS_TYPE_SMPS:return &smd_ds_smps_ops;
		case SMD_DS_TYPE_VS:return &smd_ds_switch_ops;
		case SMD_DS_TYPE_NCP:return &smd_ds_ncp_ops;
		case SMD_DS_TYPE_BOB:return &smd_ds_bob_ops;
		default:return NULL;
	}
}

static int smd_ds_parse_resource_name(const char*name,uint32_t*type){
	if(!name||!*name||strlen(name)>sizeof(uint32_t))return EINVAL;
	for(const char*at=name;*at;at++)
		if((uint8_t)*at>0x7f)return EINVAL;
	*type=smd_ds_key(name);
	return 0;
}

static smd_ds_hw_type smd_ds_parse_hw_type(of_node*node){
	char*name;
	smd_ds_hw_type type=SMD_DS_HW_UNKNOWN;
	if(!(name=of_read_string(node,"qcom,regulator-hw-type",NULL)))
		return SMD_DS_HW_UNKNOWN;
	if(!strcmp(name,"pmic4-ldo"))type=SMD_DS_HW_PMIC4_LDO;
	else if(!strcmp(name,"pmic5-ldo"))type=SMD_DS_HW_PMIC5_LDO;
	else if(!strcmp(name,"pmic4-bob"))type=SMD_DS_HW_PMIC4_BOB;
	else if(!strcmp(name,"pmic5-bob"))type=SMD_DS_HW_PMIC5_BOB;
	free(name);
	return type;
}

static int smd_ds_claim_basic(smd_ds_resource*res){
	static const unsigned int params[]={SMD_DS_ENABLE,SMD_DS_VOLTAGE,
		SMD_DS_CURRENT};
	int r;
	for(size_t i=0;i<ARRAY_SIZE(params);i++){
		if(!smd_ds_supports(res->type,params[i]))continue;
		if((r=qcom_smd_rpm_claim_key(res->rpm,res->resource_type,
		   res->resource_id,smd_ds_key(smd_ds_params[params[i]].name),
		   res)))return r;
	}
	return 0;
}

int smd_ds_resource_probe(device*dev){
	smd_ds_resource*res;
	char*name=NULL;
	uint32_t value;
	int r;

	if(unlikely(!dev||!dev->data||!dev->of.match))return EINVAL;
	res=dev->data;
	memzero(res,sizeof(*res));
	if(!(name=of_read_string(&dev->of,"qcom,resource-name",NULL)))
		return EINVAL;
	if((r=smd_ds_parse_resource_name(name,&res->resource_type)))goto fail;
	if(of_read_u32(&dev->of,"qcom,resource-id",&value)){
		r=EINVAL;
		goto fail;
	}
	res->resource_id=value;
	if(of_read_u32(&dev->of,"qcom,regulator-type",&value)){
		r=EINVAL;
		goto fail;
	}
	if(value>=SMD_DS_TYPE_MAX){
		r=EINVAL;
		goto fail;
	}
	res->type=(smd_ds_regulator_type)value;
	res->dev=dev;
	res->resource_name=name;
	name=NULL;
	if(res->type==SMD_DS_TYPE_LDO||res->type==SMD_DS_TYPE_BOB){
		if(!(res->hw_type=smd_ds_parse_hw_type(&dev->of))){
			r=EINVAL;
			goto fail;
		}
	}
	(void)of_read_u32(&dev->of,"qcom,hpm-min-load",&res->hpm_min_load);
	res->send_defaults=of_read_bool(&dev->of,"qcom,send-defaults");
	mutex_init(&res->lock,"qcom-smd-regulator-downstream");
	if(!(res->rpm=qcom_smd_rpm_get(dev))){
		r=errno==ENODEV?EPROBE_DEFER:errno?:ENODEV;
		goto fail;
	}
	if((r=smd_ds_claim_basic(res)))goto fail;
	res->magic=SMD_DS_MAGIC;
	res->probing=true;
	dev_verb(dev,"RPM-SMD resource %s type %u id %u",
		res->resource_name,res->resource_type,res->resource_id);
	return 0;
fail:
	if(res->rpm){
		qcom_smd_rpm_release_owner(res->rpm,res);
		qcom_smd_rpm_put(res->rpm);
		res->rpm=NULL;
	}
	free(name);
	free(res->resource_name);
	memzero(res,sizeof(*res));
	return r;
}

int smd_ds_resource_remove(device*dev){
	smd_ds_resource*res=dev?dev->data:NULL;
	if(unlikely(!res||res->magic!=SMD_DS_MAGIC))return EINVAL;
	if(res->count)return EBUSY;
	if(res->rpm){
		qcom_smd_rpm_release_owner(res->rpm,res);
		qcom_smd_rpm_put(res->rpm);
	}
	free(res->resource_name);
	memzero(res,sizeof(*res));
	return 0;
}

static int smd_ds_check_properties(of_node*node,smd_ds_regulator_type type){
	fdt tree;
	int property;
	if(!(tree=of_node_get_fdt(node)))return ENODEV;
	for(property=fdt_first_property_offset(tree,node->node);
	    property>=0;property=fdt_next_property_offset(tree,property)){
		const char*name=NULL;
		uint32_t value;
		unsigned int index;
		if(!fdt_getprop_by_offset(tree,property,&name,NULL))
			return EINVAL;
		if(strncmp(name,"qcom,init-",10))continue;
		for(index=0;index<SMD_DS_MAX_PARAMS;index++)
			if(!strcmp(name,smd_ds_params[index].property))break;
		if(index==SMD_DS_MAX_PARAMS){
			log_error("unknown RPM-SMD regulator key %s",name);
			return EINVAL;
		}
		if(of_read_u32(node,name,&value))return EINVAL;
		if(value<smd_ds_params[index].min||value>smd_ds_params[index].max){
			log_warn("RPM-SMD regulator %s=%u out of range",name,value);
			continue;
		}
		if(!smd_ds_supports(type,index))
			log_warn("RPM-SMD regulator type does not support %s",name);
	}
	return 0;
}

static int smd_ds_parse_modes(smd_ds_voter*voter,of_node*node){
	int count=of_count_u32(node,"qcom,supported-modes");
	int currents=of_count_u32(node,"qcom,mode-threshold-currents");
	uint32_t generic,threshold,hardware;
	unsigned int used=0;

	if(count<0)return count==-FDT_ERR_NOTFOUND?0:EINVAL;
	if(!count||count>(int)SMD_DS_MAX_MODES||currents!=count)return EINVAL;
	for(int i=0;i<count;i++){
		if(of_read_u32_index(node,"qcom,supported-modes",i,&generic))
			return EINVAL;
		if(of_read_u32_index(node,"qcom,mode-threshold-currents",i,&threshold))
			return EINVAL;
		if(generic>=SMD_DS_MAX_MODES)return EINVAL;
		if(smd_ds_hw_mode_from_framework(
		   voter->res->hw_type,generic,&hardware)){
			log_warn("RPM-SMD regulator mode %u is not supported",generic);
			continue;
		}
		if(used&&threshold<=voter->modes[used-1].min_load_uA)return EINVAL;
		voter->modes[used++]=(smd_ds_mode){
			.generic=generic,
			.hardware=hardware,
			.min_load_uA=threshold,
		};
	}
	voter->mode_count=used;
	return 0;
}

static int smd_ds_voter_claim(smd_ds_voter*voter){
	smd_ds_resource*res=voter->res;
	/*
	 * Voters of one resource aggregate into a single RPM request, so the
	 * resource owns every parameter they use.
	 */
	int r;
	for(unsigned int i=0;i<SMD_DS_MAX_PARAMS;i++){
		if(!smd_ds_param_valid(voter,i))continue;
		if((r=qcom_smd_rpm_claim_key(res->rpm,res->resource_type,
		   res->resource_id,smd_ds_key(smd_ds_params[i].name),res)))
			return r;
	}
	return 0;
}

static int smd_ds_voter_parse(smd_ds_voter*voter,of_node*node){
	smd_ds_resource*res=voter->res;
	uint32_t set,value;
	int r;

	if(!(voter->name=of_read_string(node,"regulator-name",NULL)))
		return EINVAL;
	if(of_read_u32(node,"qcom,set",&set))return EINVAL;
	if(!(set&SMD_DS_MODE_MASK)||(set&~SMD_DS_MODE_MASK))return EINVAL;
	voter->set_active=!!(set&1U);
	voter->set_sleep=!!(set&2U);
	voter->always_send_voltage=of_read_bool(node,"qcom,always-send-voltage");
	voter->always_send_current=of_read_bool(node,"qcom,always-send-current");
	(void)of_read_u32(node,"qcom,system-load",&voter->system_load);
	voter->voltage_index=SMD_DS_VOLTAGE;
	voter->mode_index=res->type==SMD_DS_TYPE_BOB?
		SMD_DS_MODE_BOB:SMD_DS_MODE_LDO;
	if(res->type==SMD_DS_TYPE_SMPS)voter->mode_index=SMD_DS_MODE_SMPS;
	if((r=smd_ds_check_properties(node,res->type)))return r;
	for(unsigned int i=0;i<SMD_DS_MAX_PARAMS;i++){
		if(of_read_u32(node,smd_ds_params[i].property,&value))continue;
		if(value<smd_ds_params[i].min||value>smd_ds_params[i].max)
			continue;
		if(!smd_ds_supports(res->type,i))continue;
		if(i==SMD_DS_MODE_LDO||i==SMD_DS_MODE_BOB){
			uint32_t hardware;
			if(smd_ds_hw_mode_from_generic(
			   res->hw_type,value,&hardware))continue;
			value=hardware;
		}
		voter->param[i]=value;
		voter->valid|=1U<<i;
	}
	if(of_count_u32(node,"qcom,enable-with-pin-ctrl")>0){
		if(!smd_ds_supports(res->type,SMD_DS_PIN_CTRL_ENABLE))return EINVAL;
		if(of_count_u32(node,"qcom,enable-with-pin-ctrl")!=2)return EINVAL;
		if(of_read_u32_index(node,"qcom,enable-with-pin-ctrl",0,&value))
			return EINVAL;
		if(value>0xFU)return EINVAL;
		voter->pin_ctrl_mask[0]=value;
		if(of_read_u32_index(node,"qcom,enable-with-pin-ctrl",1,&value))
			return EINVAL;
		if(value>0xFU)return EINVAL;
		voter->pin_ctrl_mask[1]=value;
		voter->use_pin_ctrl=true;
	}
	if(res->type==SMD_DS_TYPE_BOB||res->type==SMD_DS_TYPE_LDO)
		if((r=smd_ds_parse_modes(voter,node)))return r;
	return 0;
}

static void smd_ds_voter_unlink(smd_ds_voter*voter){
	smd_ds_resource*res=voter->res;
	mutex_lock_uninterruptible(&res->lock);
	for(unsigned int i=0;i<res->count;i++)
		if(res->voters[i]==voter){
			for(unsigned int j=i+1;j<res->count;j++)
				res->voters[j-1]=res->voters[j];
			res->count--;
			res->voters[res->count]=NULL;
			break;
		}
	mutex_unlock(&res->lock);
}

int smd_ds_voter_probe(device*dev){
	smd_ds_voter*voter;
	smd_ds_resource*res;
	regulator_config config;
	of_node node;
	int r;

	if(unlikely(!dev||!dev->data||!dev->of.match))return EINVAL;
	if(unlikely(!dev->parent))return ENODEV;
	res=dev->parent->data;
	if(!res||res->magic!=SMD_DS_MAGIC)return EPROBE_DEFER;
	if(res->count>=SMD_DS_MAX_VOTERS)return E2BIG;
	voter=dev->data;
	memzero(voter,sizeof(*voter));
	voter->dev=dev;
	voter->res=res;
	node=dev->of;
	if((r=smd_ds_voter_parse(voter,&node)))goto fail;
	if((r=smd_ds_voter_claim(voter)))goto fail;
	voter->desc=(regulator_desc){
		.name=voter->name,
		.ops=smd_ds_ops(res->type),
		.n_voltages=res->type==SMD_DS_TYPE_VS?0:
			SMD_DS_MAX_UV/1000U+1U,
		.min_uV=0,
		.uV_step=1000U,
	};
	if(!voter->desc.ops){
		r=EINVAL;
		goto fail;
	}
	if(of_read_bool(&node,"parent-supply"))voter->desc.supply_name="parent";
	memzero(&config,sizeof(config));
	config.dev=dev;
	config.of_node=&node;
	config.driver_data=voter;
	if(!(voter->rdev=regulator_register(&voter->desc,&config))){
		r=errno?:EIO;
		goto fail;
	}
	mutex_lock_uninterruptible(&res->lock);
	res->voters[res->count++]=voter;
	mutex_unlock(&res->lock);
	if(res->send_defaults){
		mutex_lock_uninterruptible(&res->lock);
		r=smd_ds_update(voter);
		mutex_unlock(&res->lock);
		if(r){
			smd_ds_voter_unlink(voter);
			goto fail_registered;
		}
	}
	dev_verb(dev,"registered RPM-SMD voter %s",voter->name);
	return 0;
fail_registered:
	regulator_unregister(voter->rdev);
	voter->rdev=NULL;
fail:
	free(voter->name);
	memzero(voter,sizeof(*voter));
	return r;
}

int smd_ds_voter_remove(device*dev){
	smd_ds_voter*voter=dev?dev->data:NULL;
	int r;
	if(unlikely(!voter||!voter->res))return EINVAL;
	if(voter->rdev&&(r=regulator_unregister(voter->rdev)))return r;
	voter->rdev=NULL;
	smd_ds_voter_unlink(voter);
	free(voter->name);
	memzero(voter,sizeof(*voter));
	return 0;
}

static of_match smd_ds_resource_matches[]={
	{"qcom,rpm-smd-regulator-resource",NULL},
	{NULL,NULL},
};

static of_match smd_ds_voter_matches[]={
	{"qcom,rpm-smd-regulator",NULL},
	{NULL,NULL},
};

driver smd_ds_resource_driver={
	.id="qcom-smd-regulator-downstream",
	.name="Qualcomm downstream RPM-SMD regulators",
	.type=DRIVER_REG,
	.data_size=sizeof(smd_ds_resource),
	.probe=smd_ds_resource_probe,
	.remove=smd_ds_resource_remove,
	.of=smd_ds_resource_matches,
};

driver smd_ds_voter_driver={
	.id="qcom-smd-regulator-downstream-voter",
	.name="Qualcomm downstream RPM-SMD regulator voters",
	.type=DRIVER_REG,
	.data_size=sizeof(smd_ds_voter),
	.probe=smd_ds_voter_probe,
	.remove=smd_ds_voter_remove,
	.of=smd_ds_voter_matches,
};

REGISTER_DRIVER(smd_ds_resource_driver);
REGISTER_DRIVER(smd_ds_voter_driver);
