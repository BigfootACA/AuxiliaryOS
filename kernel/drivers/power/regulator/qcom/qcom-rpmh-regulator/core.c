/*
 * Copyright (C) 2026 BigfootACA <bigfoot@classfun.cn>
 * SPDX-License-Identifier: LGPL-3.0-or-later
 * Qualcomm RPMh regulators, adapted from Linux qcom-rpmh-regulator.c.
 */

#define TAG "qcom-rpmh-regulator"
#include"qcom-rpmh-regulator.h"

static bool test_last_wait;
static unsigned test_writes;

bool qcom_rpmh_regulator_test_last_wait(void){
	return test_last_wait;
}

unsigned qcom_rpmh_regulator_test_writes(void){
	return test_writes;
}

void qcom_rpmh_regulator_test_reset(void){
	test_last_wait=false;
	test_writes=0;
}

static int rpmh_regulator_send(rpmh_vreg*vreg,uint32_t offset,uint32_t value,bool wait){
	qcom_rpmh_command command={
		.address=vreg->address+offset,
		.data=value,
		.wait=wait||vreg->always_wait_for_ack,
	};
	bool ack=wait||vreg->always_wait_for_ack;
	test_last_wait=ack;
	test_writes++;
	if(ack)
		return qcom_rpmh_write(vreg->dev,QCOM_RPMH_ACTIVE_ONLY_STATE,&command,1);
	return qcom_rpmh_write_async(vreg->dev,QCOM_RPMH_ACTIVE_ONLY_STATE,&command,1);
}

static int rpmh_regulator_list_voltage(regulator_dev*rdev,unsigned selector){
	rpmh_vreg*vreg=regulator_get_drvdata(rdev);
	const struct linear_range*range;
	uint64_t voltage;
	if(unlikely(!vreg||!vreg->hw_data||selector>=(unsigned)vreg->hw_data->n_voltages))
		return -EINVAL;
	for(int i=0;i<vreg->hw_data->n_linear_ranges;i++){
		range=&vreg->hw_data->voltage_ranges[i];
		if(selector<range->min_sel||selector>range->max_sel)continue;
		voltage=(uint64_t)range->min+
			(uint64_t)(selector-range->min_sel)*range->step;
		return voltage>INT_MAX?-ERANGE:(int)voltage;
	}
	return -EINVAL;
}

static int rpmh_regulator_set_voltage_raw(rpmh_vreg*vreg,unsigned selector,bool wait){
	int voltage=rpmh_regulator_list_voltage(vreg->rdev,selector);
	int r;
	if(voltage<0)return -voltage;
	r=rpmh_regulator_send(vreg,RPMH_REGULATOR_REG_VRM_VOLTAGE,((uint32_t)voltage+999U)/1000U,wait);
	if(!r)vreg->voltage_selector=(int)selector;
	return r;
}

static int rpmh_regulator_set_voltage_sel(regulator_dev*rdev,unsigned selector){
	rpmh_vreg*vreg=regulator_get_drvdata(rdev);
	if(unlikely(!vreg))return EINVAL;
	if(vreg->enabled<0){
		vreg->voltage_selector=(int)selector;
		return 0;
	}
	return rpmh_regulator_set_voltage_raw(vreg,selector,vreg->voltage_selector<0||(int)selector>vreg->voltage_selector);
}

static int rpmh_regulator_get_voltage_sel(regulator_dev*rdev){
	rpmh_vreg*vreg=regulator_get_drvdata(rdev);
	if(unlikely(!vreg))return -EINVAL;
	return vreg->voltage_selector>=0?vreg->voltage_selector:-ENOTSUP;
}

static int rpmh_regulator_set_enable(regulator_dev*rdev,bool enable){
	rpmh_vreg*vreg=regulator_get_drvdata(rdev);
	int r;
	if(unlikely(!vreg))return EINVAL;
	if(vreg->enabled<0&&vreg->voltage_selector>=0){
		r=rpmh_regulator_set_voltage_raw(vreg,(unsigned)vreg->voltage_selector,true);
		if(r)return r;
	}
	r=rpmh_regulator_send(vreg,RPMH_REGULATOR_REG_ENABLE,enable?1U:0U,enable);
	if(!r)vreg->enabled=enable?1:0;
	return r;
}

static int rpmh_regulator_enable(regulator_dev*rdev){
	return rpmh_regulator_set_enable(rdev,true);
}

static int rpmh_regulator_disable(regulator_dev*rdev){
	return rpmh_regulator_set_enable(rdev,false);
}

static int rpmh_regulator_is_enabled(regulator_dev*rdev){
	rpmh_vreg*vreg=regulator_get_drvdata(rdev);
	if(unlikely(!vreg))return -EINVAL;
	/* Unknown until the first vote. */
	return vreg->enabled>=0?vreg->enabled:-ENOTSUP;
}

static bool rpmh_valid_mode(unsigned mode){
	return mode==REGULATOR_MODE_FAST||mode==REGULATOR_MODE_NORMAL||
		mode==REGULATOR_MODE_IDLE||mode==REGULATOR_MODE_STANDBY;
}

int rpmh_regulator_set_mode_bypass(rpmh_vreg*vreg,unsigned mode,bool bypassed){
	int pmic_mode;
	if(unlikely(!vreg||!rpmh_valid_mode(mode)||!vreg->hw_data->pmic_mode_map))
		return EINVAL;
	pmic_mode=vreg->hw_data->pmic_mode_map[mode];
	if(pmic_mode<0)return -pmic_mode;
	if(bypassed){
		if(!vreg->hw_data->bypass_supported)return EINVAL;
		pmic_mode=(int)vreg->hw_data->bypass_mode;
	}
	return rpmh_regulator_send(vreg,RPMH_REGULATOR_REG_VRM_MODE,(uint32_t)pmic_mode,true);
}

static int rpmh_regulator_set_mode(regulator_dev*rdev,unsigned mode){
	rpmh_vreg*vreg=regulator_get_drvdata(rdev);
	int r;
	if(unlikely(!vreg))return EINVAL;
	if(vreg->mode==mode)return 0;
	r=rpmh_regulator_set_mode_bypass(vreg,mode,vreg->bypassed);
	if(!r)vreg->mode=mode;
	return r;
}

static unsigned rpmh_regulator_get_mode(regulator_dev*rdev){
	rpmh_vreg*vreg=regulator_get_drvdata(rdev);
	return vreg?vreg->mode:REGULATOR_MODE_INVALID;
}

static unsigned rpmh_regulator_get_optimum_mode(regulator_dev*rdev,int input_uV,int output_uV,int load_uA){
	rpmh_vreg*vreg=regulator_get_drvdata(rdev);
	(void)input_uV,(void)output_uV;
	return vreg&&load_uA>=vreg->hw_data->hpm_min_load_uA?
		REGULATOR_MODE_NORMAL:REGULATOR_MODE_IDLE;
}

static int rpmh_regulator_set_bypass(regulator_dev*rdev,bool enable){
	rpmh_vreg*vreg=regulator_get_drvdata(rdev);
	int r;
	if(unlikely(!vreg||vreg->mode==REGULATOR_MODE_INVALID))return EINVAL;
	if(vreg->bypassed==enable)return 0;
	r=rpmh_regulator_set_mode_bypass(vreg,vreg->mode,enable);
	if(!r)vreg->bypassed=enable;
	return r;
}

static int rpmh_regulator_get_bypass(regulator_dev*rdev,bool*enable){
	rpmh_vreg*vreg=regulator_get_drvdata(rdev);
	if(unlikely(!vreg||!enable))return EINVAL;
	*enable=vreg->bypassed;
	return 0;
}

const regulator_ops rpmh_regulator_vrm_ops={
	.enable=rpmh_regulator_enable,
	.disable=rpmh_regulator_disable,
	.is_enabled=rpmh_regulator_is_enabled,
	.list_voltage=rpmh_regulator_list_voltage,
	.set_voltage_sel=rpmh_regulator_set_voltage_sel,
	.get_voltage_sel=rpmh_regulator_get_voltage_sel,
	.set_mode=rpmh_regulator_set_mode,
	.get_mode=rpmh_regulator_get_mode,
};

const regulator_ops rpmh_regulator_vrm_drms_ops={
	.enable=rpmh_regulator_enable,
	.disable=rpmh_regulator_disable,
	.is_enabled=rpmh_regulator_is_enabled,
	.list_voltage=rpmh_regulator_list_voltage,
	.set_voltage_sel=rpmh_regulator_set_voltage_sel,
	.get_voltage_sel=rpmh_regulator_get_voltage_sel,
	.set_mode=rpmh_regulator_set_mode,
	.get_mode=rpmh_regulator_get_mode,
	.get_optimum_mode=rpmh_regulator_get_optimum_mode,
};

const regulator_ops rpmh_regulator_vrm_bypass_ops={
	.enable=rpmh_regulator_enable,
	.disable=rpmh_regulator_disable,
	.is_enabled=rpmh_regulator_is_enabled,
	.list_voltage=rpmh_regulator_list_voltage,
	.set_voltage_sel=rpmh_regulator_set_voltage_sel,
	.get_voltage_sel=rpmh_regulator_get_voltage_sel,
	.set_mode=rpmh_regulator_set_mode,
	.get_mode=rpmh_regulator_get_mode,
	.set_bypass=rpmh_regulator_set_bypass,
	.get_bypass=rpmh_regulator_get_bypass,
};

const regulator_ops rpmh_regulator_xob_ops={
	.enable=rpmh_regulator_enable,
	.disable=rpmh_regulator_disable,
	.is_enabled=rpmh_regulator_is_enabled,
};

const int pmic_mode_map_pmic4_ldo[REGULATOR_MODE_STANDBY+1]={
	[REGULATOR_MODE_INVALID]=-EINVAL,
	[REGULATOR_MODE_STANDBY]=PMIC4_LDO_MODE_RETENTION,
	[REGULATOR_MODE_IDLE]=PMIC4_LDO_MODE_LPM,
	[REGULATOR_MODE_NORMAL]=PMIC4_LDO_MODE_HPM,
	[REGULATOR_MODE_FAST]=-EINVAL,
};
const int pmic_mode_map_pmic5_ldo[REGULATOR_MODE_STANDBY+1]={
	[REGULATOR_MODE_INVALID]=-EINVAL,
	[REGULATOR_MODE_STANDBY]=PMIC5_LDO_MODE_RETENTION,
	[REGULATOR_MODE_IDLE]=PMIC5_LDO_MODE_LPM,
	[REGULATOR_MODE_NORMAL]=PMIC5_LDO_MODE_HPM,
	[REGULATOR_MODE_FAST]=-EINVAL,
};
const int pmic_mode_map_pmic5_ldo_hpm[REGULATOR_MODE_STANDBY+1]={
	[REGULATOR_MODE_INVALID]=-EINVAL,
	[REGULATOR_MODE_STANDBY]=-EINVAL,
	[REGULATOR_MODE_IDLE]=-EINVAL,
	[REGULATOR_MODE_NORMAL]=PMIC5_LDO_MODE_HPM,
	[REGULATOR_MODE_FAST]=-EINVAL,
};
const int pmic_mode_map_pmic530_ldo[REGULATOR_MODE_STANDBY+1]={
	[REGULATOR_MODE_INVALID]=-EINVAL,
	[REGULATOR_MODE_STANDBY]=PMIC530_LDO_MODE_RETENTION,
	[REGULATOR_MODE_IDLE]=PMIC530_LDO_MODE_LPM,
	[REGULATOR_MODE_NORMAL]=PMIC530_LDO_MODE_OPM,
	[REGULATOR_MODE_FAST]=PMIC530_LDO_MODE_HPM,
};
const int pmic_mode_map_pmic4_smps[REGULATOR_MODE_STANDBY+1]={
	[REGULATOR_MODE_INVALID]=-EINVAL,
	[REGULATOR_MODE_STANDBY]=PMIC4_SMPS_MODE_RETENTION,
	[REGULATOR_MODE_IDLE]=PMIC4_SMPS_MODE_PFM,
	[REGULATOR_MODE_NORMAL]=PMIC4_SMPS_MODE_AUTO,
	[REGULATOR_MODE_FAST]=PMIC4_SMPS_MODE_PWM,
};
const int pmic_mode_map_pmic5_smps[REGULATOR_MODE_STANDBY+1]={
	[REGULATOR_MODE_INVALID]=-EINVAL,
	[REGULATOR_MODE_STANDBY]=PMIC5_SMPS_MODE_RETENTION,
	[REGULATOR_MODE_IDLE]=PMIC5_SMPS_MODE_PFM,
	[REGULATOR_MODE_NORMAL]=PMIC5_SMPS_MODE_AUTO,
	[REGULATOR_MODE_FAST]=PMIC5_SMPS_MODE_PWM,
};
const int pmic_mode_map_pmic4_bob[REGULATOR_MODE_STANDBY+1]={
	[REGULATOR_MODE_INVALID]=-EINVAL,
	[REGULATOR_MODE_STANDBY]=-EINVAL,
	[REGULATOR_MODE_IDLE]=PMIC4_BOB_MODE_PFM,
	[REGULATOR_MODE_NORMAL]=PMIC4_BOB_MODE_AUTO,
	[REGULATOR_MODE_FAST]=PMIC4_BOB_MODE_PWM,
};
const int pmic_mode_map_pmic5_bob[REGULATOR_MODE_STANDBY+1]={
	[REGULATOR_MODE_INVALID]=-EINVAL,
	[REGULATOR_MODE_STANDBY]=-EINVAL,
	[REGULATOR_MODE_IDLE]=PMIC5_BOB_MODE_PFM,
	[REGULATOR_MODE_NORMAL]=PMIC5_BOB_MODE_AUTO,
	[REGULATOR_MODE_FAST]=PMIC5_BOB_MODE_PWM,
};

unsigned rpmh_regulator_pmic4_ldo_of_map_mode(unsigned mode){
	static const unsigned map[]={
		REGULATOR_MODE_STANDBY,
		REGULATOR_MODE_IDLE,
		REGULATOR_MODE_INVALID,
		REGULATOR_MODE_NORMAL,
	};
	return mode<ARRAY_SIZE(map)?map[mode]:REGULATOR_MODE_INVALID;
}
unsigned rpmh_regulator_pmic530_ldo_of_map_mode(unsigned mode){
	static const unsigned map[]={
		REGULATOR_MODE_STANDBY,
		REGULATOR_MODE_IDLE,
		REGULATOR_MODE_NORMAL,
		REGULATOR_MODE_FAST,
	};
	return mode<ARRAY_SIZE(map)?map[mode]:REGULATOR_MODE_INVALID;
}
unsigned rpmh_regulator_pmic4_smps_of_map_mode(unsigned mode){
	static const unsigned map[]={
		REGULATOR_MODE_STANDBY,
		REGULATOR_MODE_IDLE,
		REGULATOR_MODE_NORMAL,
		REGULATOR_MODE_FAST,
	};
	return mode<ARRAY_SIZE(map)?map[mode]:REGULATOR_MODE_INVALID;
}
unsigned rpmh_regulator_pmic4_bob_of_map_mode(unsigned mode){
	static const unsigned map[]={
		REGULATOR_MODE_INVALID,
		REGULATOR_MODE_IDLE,
		REGULATOR_MODE_NORMAL,
		REGULATOR_MODE_FAST,
	};
	return mode<ARRAY_SIZE(map)?map[mode]:REGULATOR_MODE_INVALID;
}
