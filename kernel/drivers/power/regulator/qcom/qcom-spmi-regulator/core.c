/*
 * Copyright (C) 2026 BigfootACA <bigfoot@classfun.cn>
 * SPDX-License-Identifier: LGPL-3.0-or-later
 *
 * Qualcomm SPMI regulator operations and registration, adapted from Linux
 * drivers/regulator/qcom_spmi-regulator.c.
 */

#define TAG "qcom-spmi-regulator"
#include<defines.h>
#include<errno.h>
#include<stdint.h>
#include<stddef.h>
#include<stdbool.h>
#include<stdlib.h>
#include<string.h>
#include<libfdt.h>
#include<kernel/core/log.h>
#include<kernel/core/kernel.h>
#include<kernel/core/of.h>
#include<kernel/core/driver.h>
#include<kernel/power/regulator.h>
#include<kernel/soc/spmi.h>
#include"spmi-regulator.h"

static int spmi_regulator_read_bus(
	void*ctx,uint16_t addr,uint8_t*buf,size_t len
){
	struct spmi_regulator*vreg=ctx;
	int r;
	if(unlikely(!vreg))return -EINVAL;
	r=spmi_read(&vreg->spmi,addr,buf,len);
	return r<0?r:-r;
}

static int spmi_regulator_write_bus(
	void*ctx,uint16_t addr,const uint8_t*buf,size_t len
){
	struct spmi_regulator*vreg=ctx;
	int r;
	if(unlikely(!vreg))return -EINVAL;
	r=spmi_write(&vreg->spmi,addr,buf,len);
	return r<0?r:-r;
}

static int spmi_regulator_update_bus(
	void*ctx,uint16_t addr,uint8_t mask,uint8_t val
){
	struct spmi_regulator*vreg=ctx;
	int r;
	if(unlikely(!vreg))return -EINVAL;
	r=spmi_update_bits(&vreg->spmi,addr,mask,val);
	return r<0?r:-r;
}

static void spmi_regulator_io_init(struct spmi_regulator*vreg){
	vreg->io.ctx=vreg;
	vreg->io.read=spmi_regulator_read_bus;
	vreg->io.write=spmi_regulator_write_bus;
	vreg->io.update_bits=spmi_regulator_update_bus;
}

int spmi_regulator_write_reg(
	struct spmi_regulator*vreg,uint16_t addr,const uint8_t*buf,size_t len
){
	uint32_t absolute;
	int r;
	if(unlikely(!vreg||!vreg->io.write||!buf||!len))return -EINVAL;
	if(len>UINT16_MAX)return -EINVAL;
	absolute=(uint32_t)vreg->base+addr;
	if(absolute+len-1>UINT16_MAX)return -ERANGE;
	r=vreg->io.write(vreg->io.ctx,(uint16_t)absolute,buf,len);
	return r<0?r:-r;
}

int spmi_regulator_update_reg(
	struct spmi_regulator*vreg,uint16_t addr,uint8_t mask,uint8_t val
){
	uint32_t absolute;
	int r;
	if(unlikely(!vreg||!vreg->io.update_bits))return -EINVAL;
	absolute=(uint32_t)vreg->base+addr;
	if(absolute>UINT16_MAX)return -ERANGE;
	r=vreg->io.update_bits(vreg->io.ctx,(uint16_t)absolute,mask,val);
	return r<0?r:-r;
}

static int spmi_regulator_common_get_voltage_sel(regulator_dev*rdev);
static int spmi_regulator_single_get_voltage_sel(regulator_dev*rdev);
static int spmi_regulator_ftsmps426_get_voltage_sel(regulator_dev*rdev);
static int spmi_regulator_ult_lo_get_voltage_sel(regulator_dev*rdev);

static int spmi_regulator_ramp_wait(
	struct spmi_regulator*vreg,unsigned old_selector,unsigned new_selector
){
	uint64_t delay_us;
	int r;
	r=spmi_regulator_ramp_time_us(vreg,(int)old_selector,
		(int)new_selector,&delay_us);
	if(r)return r;
	if(delay_us)usleep(delay_us);
	return 0;
}

/* The register helpers return negative errno, the actions positive. */
static int spmi_regulator_enable(regulator_dev*rdev){
	struct spmi_regulator*vreg=regulator_get_drvdata(rdev);
	if(unlikely(!vreg))return EINVAL;
	return -spmi_regulator_update_reg(vreg,SPMI_COMMON_REG_ENABLE,
		SPMI_COMMON_ENABLE_MASK,SPMI_COMMON_ENABLE);
}

static int spmi_regulator_disable(regulator_dev*rdev){
	struct spmi_regulator*vreg=regulator_get_drvdata(rdev);
	if(unlikely(!vreg))return EINVAL;
	return -spmi_regulator_update_reg(vreg,SPMI_COMMON_REG_ENABLE,
		SPMI_COMMON_ENABLE_MASK,SPMI_COMMON_DISABLE);
}

static int spmi_regulator_is_enabled(regulator_dev*rdev){
	struct spmi_regulator*vreg=regulator_get_drvdata(rdev);
	uint8_t reg;
	int r;
	if(unlikely(!vreg))return -EINVAL;
	r=spmi_regulator_read_reg(vreg,SPMI_COMMON_REG_ENABLE,&reg,1);
	if(r)return r;
	return !!(reg&SPMI_COMMON_ENABLE_MASK);
}

static int spmi_regulator_list_voltage_op(
	regulator_dev*rdev,unsigned selector
){
	struct spmi_regulator*vreg=regulator_get_drvdata(rdev);
	if(unlikely(!vreg))return -EINVAL;
	return spmi_regulator_list_voltage(vreg,selector);
}

static const struct spmi_voltage_range*spmi_regulator_range_by_sel(
	struct spmi_regulator*vreg,uint8_t range_sel
){
	if(!vreg||!vreg->set_points||!vreg->set_points->range)return NULL;
	for(unsigned i=0;i<vreg->set_points->count;i++)
		if(vreg->set_points->range[i].range_sel==range_sel)
			return &vreg->set_points->range[i];
	return NULL;
}

static int spmi_regulator_common_set_voltage_sel(
	regulator_dev*rdev,unsigned selector
){
	struct spmi_regulator*vreg=regulator_get_drvdata(rdev);
	uint8_t range_sel,voltage_sel,buf[2];
	int old,r;
	if(unlikely(!vreg))return EINVAL;
	if((old=spmi_regulator_common_get_voltage_sel(rdev))<0)return -old;
	r=spmi_regulator_sw_selector_to_hw(vreg,selector,&range_sel,
		&voltage_sel);
	if(r)return -r;
	buf[0]=range_sel;
	buf[1]=voltage_sel;
	if((r=spmi_regulator_write_reg(vreg,SPMI_COMMON_REG_VOLTAGE_RANGE,
	   buf,sizeof(buf))))return -r;
	return -spmi_regulator_ramp_wait(vreg,(unsigned)old,selector);
}

static int spmi_regulator_common_get_voltage_sel(regulator_dev*rdev){
	struct spmi_regulator*vreg=regulator_get_drvdata(rdev);
	const struct spmi_voltage_range*range;
	uint8_t range_sel,voltage_sel;
	int r;
	if(unlikely(!vreg))return -EINVAL;
	r=spmi_regulator_read_reg(vreg,SPMI_COMMON_REG_VOLTAGE_RANGE,
		&range_sel,1);
	if(r)return r;
	r=spmi_regulator_read_reg(vreg,SPMI_COMMON_REG_VOLTAGE_SET,
		&voltage_sel,1);
	if(r)return r;
	range=spmi_regulator_range_by_sel(vreg,range_sel);
	if(!range)return -EINVAL;
	return spmi_regulator_hw_selector_to_sw(vreg,voltage_sel,range);
}

static int spmi_regulator_single_set_voltage_sel(
	regulator_dev*rdev,unsigned selector
){
	struct spmi_regulator*vreg=regulator_get_drvdata(rdev);
	uint8_t sel;
	int old,r;
	if(unlikely(!vreg))return EINVAL;
	if(selector>UINT8_MAX)return EINVAL;
	if((old=spmi_regulator_single_get_voltage_sel(rdev))<0)return -old;
	sel=(uint8_t)selector;
	if((r=spmi_regulator_write_reg(vreg,SPMI_COMMON_REG_VOLTAGE_SET,
	   &sel,1)))return -r;
	return -spmi_regulator_ramp_wait(vreg,(unsigned)old,selector);
}

static int spmi_regulator_single_get_voltage_sel(regulator_dev*rdev){
	struct spmi_regulator*vreg=regulator_get_drvdata(rdev);
	uint8_t selector;
	int r;
	if(unlikely(!vreg))return -EINVAL;
	r=spmi_regulator_read_reg(vreg,SPMI_COMMON_REG_VOLTAGE_SET,
		&selector,1);
	if(r)return r;
	if(selector>=vreg->n_voltages)return -EINVAL;
	return selector;
}

static int spmi_regulator_ftsmps426_set_voltage_sel(
	regulator_dev*rdev,unsigned selector
){
	struct spmi_regulator*vreg=regulator_get_drvdata(rdev);
	uint8_t buf[2];
	int old,mV,r;
	if(unlikely(!vreg))return EINVAL;
	if((old=spmi_regulator_ftsmps426_get_voltage_sel(rdev))<0)return -old;
	if((mV=spmi_regulator_list_voltage(vreg,selector))<0)return -mV;
	mV/=1000;
	buf[0]=(uint8_t)(mV&0xff);
	buf[1]=(uint8_t)(mV>>8);
	if((r=spmi_regulator_write_reg(vreg,SPMI_FTSMPS426_REG_VOLTAGE_LSB,
	   buf,sizeof(buf))))return -r;
	return -spmi_regulator_ramp_wait(vreg,(unsigned)old,selector);
}

static int spmi_regulator_ftsmps426_get_voltage_sel(regulator_dev*rdev){
	struct spmi_regulator*vreg=regulator_get_drvdata(rdev);
	const struct spmi_voltage_range*range;
	uint8_t buf[2];
	int uV,r;
	if(unlikely(!vreg||!vreg->set_points||!vreg->set_points->range))
		return -EINVAL;
	r=spmi_regulator_read_reg(vreg,SPMI_FTSMPS426_REG_VOLTAGE_LSB,
		buf,sizeof(buf));
	if(r)return r;
	uV=(((unsigned)buf[1]<<8)|buf[0])*1000;
	range=&vreg->set_points->range[0];
	if(range->step_uV<=0||uV<range->set_point_min_uV||
	   uV>range->set_point_max_uV)return -EINVAL;
	return (uV-range->set_point_min_uV)/range->step_uV;
}

static int spmi_regulator_ult_lo_set_voltage_sel(
	regulator_dev*rdev,unsigned selector
){
	struct spmi_regulator*vreg=regulator_get_drvdata(rdev);
	uint8_t range_sel,voltage_sel;
	int old,r;
	if(unlikely(!vreg))return EINVAL;
	if((old=spmi_regulator_ult_lo_get_voltage_sel(rdev))<0)return -old;
	r=spmi_regulator_sw_selector_to_hw(vreg,selector,&range_sel,
		&voltage_sel);
	if(r)return -r;
	if(range_sel==1)voltage_sel|=ULT_SMPS_RANGE_SPLIT;
	if((r=spmi_regulator_update_reg(vreg,SPMI_COMMON_REG_VOLTAGE_SET,
	   0xff,voltage_sel)))return -r;
	return -spmi_regulator_ramp_wait(vreg,(unsigned)old,selector);
}

static int spmi_regulator_ult_lo_get_voltage_sel(regulator_dev*rdev){
	struct spmi_regulator*vreg=regulator_get_drvdata(rdev);
	const struct spmi_voltage_range*range;
	uint8_t range_sel,voltage_sel;
	int r;
	if(unlikely(!vreg))return -EINVAL;
	r=spmi_regulator_read_reg(vreg,SPMI_COMMON_REG_VOLTAGE_RANGE,
		&range_sel,1);
	if(r)return r;
	r=spmi_regulator_read_reg(vreg,SPMI_COMMON_REG_VOLTAGE_SET,
		&voltage_sel,1);
	if(r)return r;
	range=spmi_regulator_range_by_sel(vreg,range_sel);
	if(!range)return -EINVAL;
	if(range->range_sel==1)voltage_sel&=(uint8_t)~ULT_SMPS_RANGE_SPLIT;
	return spmi_regulator_hw_selector_to_sw(vreg,voltage_sel,range);
}

static int spmi_regulator_common_set_mode(regulator_dev*rdev,unsigned mode){
	struct spmi_regulator*vreg=regulator_get_drvdata(rdev);
	uint8_t mask=SPMI_COMMON_MODE_HPM_MASK|SPMI_COMMON_MODE_AUTO_MASK;
	uint8_t val;
	if(unlikely(!vreg))return EINVAL;
	switch(mode){
		case REGULATOR_MODE_NORMAL:val=SPMI_COMMON_MODE_HPM_MASK;break;
		case REGULATOR_MODE_FAST:val=SPMI_COMMON_MODE_AUTO_MASK;break;
		case REGULATOR_MODE_IDLE:val=0;break;
		default:return EINVAL;
	}
	return -spmi_regulator_update_reg(vreg,SPMI_COMMON_REG_MODE,mask,val);
}

static unsigned spmi_regulator_common_get_mode(regulator_dev*rdev){
	struct spmi_regulator*vreg=regulator_get_drvdata(rdev);
	uint8_t reg;
	if(unlikely(!vreg))return REGULATOR_MODE_INVALID;
	if(spmi_regulator_read_reg(vreg,SPMI_COMMON_REG_MODE,&reg,1))
		return REGULATOR_MODE_INVALID;
	reg&=SPMI_COMMON_MODE_HPM_MASK|SPMI_COMMON_MODE_AUTO_MASK;
	if(reg==SPMI_COMMON_MODE_HPM_MASK)return REGULATOR_MODE_NORMAL;
	if(reg==SPMI_COMMON_MODE_AUTO_MASK)return REGULATOR_MODE_FAST;
	return REGULATOR_MODE_IDLE;
}

static int spmi_regulator_ftsmps426_set_mode(
	regulator_dev*rdev,unsigned mode
){
	struct spmi_regulator*vreg=regulator_get_drvdata(rdev);
	uint8_t val;
	if(unlikely(!vreg))return EINVAL;
	switch(mode){
		case REGULATOR_MODE_NORMAL:
			val=SPMI_FTSMPS426_MODE_HPM_MASK;break;
		case REGULATOR_MODE_FAST:
			val=SPMI_FTSMPS426_MODE_AUTO_MASK;break;
		case REGULATOR_MODE_IDLE:
			val=SPMI_FTSMPS426_MODE_LPM_MASK;break;
		default:return EINVAL;
	}
	return -spmi_regulator_update_reg(vreg,SPMI_COMMON_REG_MODE,
		SPMI_FTSMPS426_MODE_MASK,val);
}

static unsigned spmi_regulator_ftsmps426_get_mode(regulator_dev*rdev){
	struct spmi_regulator*vreg=regulator_get_drvdata(rdev);
	uint8_t reg;
	if(unlikely(!vreg))return REGULATOR_MODE_INVALID;
	if(spmi_regulator_read_reg(vreg,SPMI_COMMON_REG_MODE,&reg,1))
		return REGULATOR_MODE_INVALID;
	switch(reg&SPMI_FTSMPS426_MODE_MASK){
		case SPMI_FTSMPS426_MODE_HPM_MASK:return REGULATOR_MODE_NORMAL;
		case SPMI_FTSMPS426_MODE_AUTO_MASK:return REGULATOR_MODE_FAST;
		default:return REGULATOR_MODE_IDLE;
	}
}

static int spmi_regulator_hfsmps_set_mode(regulator_dev*rdev,unsigned mode){
	struct spmi_regulator*vreg=regulator_get_drvdata(rdev);
	uint8_t val;
	if(unlikely(!vreg))return EINVAL;
	switch(mode){
		case REGULATOR_MODE_NORMAL:
			val=SPMI_HFSMPS_MODE_HPM_MASK;break;
		case REGULATOR_MODE_FAST:
			val=SPMI_HFSMPS_MODE_AUTO_MASK;break;
		case REGULATOR_MODE_IDLE:
			val=vreg->logical_type==SPMI_REGULATOR_LOGICAL_TYPE_FTSMPS3?
				SPMI_HFSMPS_MODE_RETENTION_MASK:
				SPMI_HFSMPS_MODE_LPM_MASK;
			break;
		default:return EINVAL;
	}
	return -spmi_regulator_update_reg(vreg,SPMI_COMMON_REG_MODE,
		SPMI_HFSMPS_MODE_MASK,val);
}

static unsigned spmi_regulator_hfsmps_get_mode(regulator_dev*rdev){
	struct spmi_regulator*vreg=regulator_get_drvdata(rdev);
	uint8_t reg;
	if(unlikely(!vreg))return REGULATOR_MODE_INVALID;
	if(spmi_regulator_read_reg(vreg,SPMI_COMMON_REG_MODE,&reg,1))
		return REGULATOR_MODE_INVALID;
	switch(reg&SPMI_HFSMPS_MODE_MASK){
		case SPMI_HFSMPS_MODE_HPM_MASK:return REGULATOR_MODE_NORMAL;
		case SPMI_HFSMPS_MODE_AUTO_MASK:return REGULATOR_MODE_FAST;
		default:return REGULATOR_MODE_IDLE;
	}
}

static int spmi_regulator_common_set_bypass(regulator_dev*rdev,bool enable){
	struct spmi_regulator*vreg=regulator_get_drvdata(rdev);
	uint8_t mask=SPMI_COMMON_MODE_BYPASS_MASK;
	if(unlikely(!vreg))return EINVAL;
	return -spmi_regulator_update_reg(vreg,SPMI_COMMON_REG_MODE,mask,
		enable?mask:0);
}

static int spmi_regulator_common_get_bypass(
	regulator_dev*rdev,bool*enable
){
	struct spmi_regulator*vreg=regulator_get_drvdata(rdev);
	uint8_t reg;
	int r;
	if(unlikely(!vreg||!enable))return EINVAL;
	r=spmi_regulator_read_reg(vreg,SPMI_COMMON_REG_MODE,&reg,1);
	if(r)return -r;
	*enable=!!(reg&SPMI_COMMON_MODE_BYPASS_MASK);
	return 0;
}

static int spmi_regulator_common_set_load(regulator_dev*rdev,int load_uA){
	struct spmi_regulator*vreg=regulator_get_drvdata(rdev);
	if(unlikely(!vreg))return EINVAL;
	return spmi_regulator_common_set_mode(rdev,
		load_uA>=vreg->hpm_min_load?
		REGULATOR_MODE_NORMAL:REGULATOR_MODE_IDLE);
}

static const regulator_ops spmi_smps_ops={
	.enable=spmi_regulator_enable,
	.disable=spmi_regulator_disable,
	.is_enabled=spmi_regulator_is_enabled,
	.list_voltage=spmi_regulator_list_voltage_op,
	.get_voltage_sel=spmi_regulator_common_get_voltage_sel,
	.set_voltage_sel=spmi_regulator_common_set_voltage_sel,
	.set_load=spmi_regulator_common_set_load,
	.set_mode=spmi_regulator_common_set_mode,
	.get_mode=spmi_regulator_common_get_mode,
};

static const regulator_ops spmi_ldo_ops={
	.enable=spmi_regulator_enable,
	.disable=spmi_regulator_disable,
	.is_enabled=spmi_regulator_is_enabled,
	.list_voltage=spmi_regulator_list_voltage_op,
	.get_voltage_sel=spmi_regulator_common_get_voltage_sel,
	.set_voltage_sel=spmi_regulator_common_set_voltage_sel,
	.set_load=spmi_regulator_common_set_load,
	.set_mode=spmi_regulator_common_set_mode,
	.get_mode=spmi_regulator_common_get_mode,
	.set_bypass=spmi_regulator_common_set_bypass,
	.get_bypass=spmi_regulator_common_get_bypass,
};

static const regulator_ops spmi_ln_ldo_ops={
	.enable=spmi_regulator_enable,
	.disable=spmi_regulator_disable,
	.is_enabled=spmi_regulator_is_enabled,
	.list_voltage=spmi_regulator_list_voltage_op,
	.get_voltage_sel=spmi_regulator_common_get_voltage_sel,
	.set_voltage_sel=spmi_regulator_common_set_voltage_sel,
	.set_bypass=spmi_regulator_common_set_bypass,
	.get_bypass=spmi_regulator_common_get_bypass,
};

static const regulator_ops spmi_vs_ops={
	.enable=spmi_regulator_enable,
	.disable=spmi_regulator_disable,
	.is_enabled=spmi_regulator_is_enabled,
	.set_mode=spmi_regulator_common_set_mode,
	.get_mode=spmi_regulator_common_get_mode,
};

static const regulator_ops spmi_boost_ops={
	.enable=spmi_regulator_enable,
	.disable=spmi_regulator_disable,
	.is_enabled=spmi_regulator_is_enabled,
	.list_voltage=spmi_regulator_list_voltage_op,
	.get_voltage_sel=spmi_regulator_single_get_voltage_sel,
	.set_voltage_sel=spmi_regulator_single_set_voltage_sel,
};

static const regulator_ops spmi_ftsmps_ops={
	.enable=spmi_regulator_enable,
	.disable=spmi_regulator_disable,
	.is_enabled=spmi_regulator_is_enabled,
	.list_voltage=spmi_regulator_list_voltage_op,
	.get_voltage_sel=spmi_regulator_common_get_voltage_sel,
	.set_voltage_sel=spmi_regulator_common_set_voltage_sel,
	.set_load=spmi_regulator_common_set_load,
	.set_mode=spmi_regulator_common_set_mode,
	.get_mode=spmi_regulator_common_get_mode,
};

static const regulator_ops spmi_ult_lo_smps_ops={
	.enable=spmi_regulator_enable,
	.disable=spmi_regulator_disable,
	.is_enabled=spmi_regulator_is_enabled,
	.list_voltage=spmi_regulator_list_voltage_op,
	.get_voltage_sel=spmi_regulator_ult_lo_get_voltage_sel,
	.set_voltage_sel=spmi_regulator_ult_lo_set_voltage_sel,
	.set_load=spmi_regulator_common_set_load,
	.set_mode=spmi_regulator_common_set_mode,
	.get_mode=spmi_regulator_common_get_mode,
};

static const regulator_ops spmi_ult_ho_smps_ops={
	.enable=spmi_regulator_enable,
	.disable=spmi_regulator_disable,
	.is_enabled=spmi_regulator_is_enabled,
	.list_voltage=spmi_regulator_list_voltage_op,
	.get_voltage_sel=spmi_regulator_single_get_voltage_sel,
	.set_voltage_sel=spmi_regulator_single_set_voltage_sel,
	.set_load=spmi_regulator_common_set_load,
	.set_mode=spmi_regulator_common_set_mode,
	.get_mode=spmi_regulator_common_get_mode,
};

static const regulator_ops spmi_ult_ldo_ops={
	.enable=spmi_regulator_enable,
	.disable=spmi_regulator_disable,
	.is_enabled=spmi_regulator_is_enabled,
	.list_voltage=spmi_regulator_list_voltage_op,
	.get_voltage_sel=spmi_regulator_single_get_voltage_sel,
	.set_voltage_sel=spmi_regulator_single_set_voltage_sel,
	.set_load=spmi_regulator_common_set_load,
	.set_mode=spmi_regulator_common_set_mode,
	.get_mode=spmi_regulator_common_get_mode,
	.set_bypass=spmi_regulator_common_set_bypass,
	.get_bypass=spmi_regulator_common_get_bypass,
};

static const regulator_ops spmi_ftsmps426_ops={
	.enable=spmi_regulator_enable,
	.disable=spmi_regulator_disable,
	.is_enabled=spmi_regulator_is_enabled,
	.list_voltage=spmi_regulator_list_voltage_op,
	.get_voltage_sel=spmi_regulator_ftsmps426_get_voltage_sel,
	.set_voltage_sel=spmi_regulator_ftsmps426_set_voltage_sel,
	.set_load=spmi_regulator_common_set_load,
	.set_mode=spmi_regulator_ftsmps426_set_mode,
	.get_mode=spmi_regulator_ftsmps426_get_mode,
};

static const regulator_ops spmi_hfs430_ops={
	.enable=spmi_regulator_enable,
	.disable=spmi_regulator_disable,
	.is_enabled=spmi_regulator_is_enabled,
	.list_voltage=spmi_regulator_list_voltage_op,
	.get_voltage_sel=spmi_regulator_ftsmps426_get_voltage_sel,
	.set_voltage_sel=spmi_regulator_ftsmps426_set_voltage_sel,
	.set_mode=spmi_regulator_ftsmps426_set_mode,
	.get_mode=spmi_regulator_ftsmps426_get_mode,
};

static const regulator_ops spmi_hfsmps_ops={
	.enable=spmi_regulator_enable,
	.disable=spmi_regulator_disable,
	.is_enabled=spmi_regulator_is_enabled,
	.list_voltage=spmi_regulator_list_voltage_op,
	.get_voltage_sel=spmi_regulator_ftsmps426_get_voltage_sel,
	.set_voltage_sel=spmi_regulator_ftsmps426_set_voltage_sel,
	.set_load=spmi_regulator_common_set_load,
	.set_mode=spmi_regulator_hfsmps_set_mode,
	.get_mode=spmi_regulator_hfsmps_get_mode,
};

static const regulator_ops*spmi_regulator_ops(
	enum spmi_regulator_ops_id id
){
	switch(id){
		case SPMI_REGULATOR_OPS_SMPS:return &spmi_smps_ops;
		case SPMI_REGULATOR_OPS_LDO:return &spmi_ldo_ops;
		case SPMI_REGULATOR_OPS_LN_LDO:return &spmi_ln_ldo_ops;
		case SPMI_REGULATOR_OPS_VS:return &spmi_vs_ops;
		case SPMI_REGULATOR_OPS_BOOST:return &spmi_boost_ops;
		case SPMI_REGULATOR_OPS_FTSMPS:return &spmi_ftsmps_ops;
		case SPMI_REGULATOR_OPS_FTSMPS426:return &spmi_ftsmps426_ops;
		case SPMI_REGULATOR_OPS_HFS430:return &spmi_hfs430_ops;
		case SPMI_REGULATOR_OPS_HFSMPS:return &spmi_hfsmps_ops;
		case SPMI_REGULATOR_OPS_ULT_LDO:return &spmi_ult_ldo_ops;
		case SPMI_REGULATOR_OPS_ULT_LO_SMPS:return &spmi_ult_lo_smps_ops;
		case SPMI_REGULATOR_OPS_ULT_HO_SMPS:return &spmi_ult_ho_smps_ops;
		default:return NULL;
	}
}

static const struct spmi_regulator_rail*spmi_regulator_find_rail(
	const struct spmi_regulator_table*table,const char*node_name
){
	size_t length;
	if(unlikely(!table||!table->rails||!node_name))return NULL;
	length=strcspn(node_name,"@");
	for(size_t i=0;i<table->num_rails;i++)
		if(strlen(table->rails[i].name)==length&&
		   !strncmp(table->rails[i].name,node_name,length))
			return &table->rails[i];
	return NULL;
}

static void spmi_regulator_destroy(struct spmi_regulator*vreg){
	if(unlikely(!vreg))return;
	free(vreg);
}

static void spmi_regulator_rollback(spmi_regulator_data*data){
	while(data->count){
		struct spmi_regulator*vreg=data->rails[data->count-1];
		if(vreg&&vreg->rdev){
			int r=regulator_unregister(vreg->rdev);
			if(r){
				log_error("rollback unregister %s failed: %s",
					vreg->desc.name,strerror(r));
				break;
			}
			vreg->rdev=NULL;
		}
		data->rails[--data->count]=NULL;
		spmi_regulator_destroy(vreg);
	}
}

int qcom_spmi_regulator_core_probe(device*dev){
	spmi_regulator_data*data;
	const struct spmi_regulator_table*table;
	fdt tree;
	int node,r;
	if(unlikely(!dev||!dev->data||!dev->of.match))RET(EINVAL);
	table=dev->of.match->data;
	if(unlikely(!table||!table->rails||!table->num_rails||
	   table->num_rails>SPMI_REG_MAX_RAILS))RET(EINVAL);
	data=dev->data;
	memzero(data,sizeof(*data));
	data->dev=dev;
	data->table=table;
	if(!(tree=of_node_get_fdt(&dev->of)))RET(ENODEV);
	fdt_for_each_subnode(node,tree,dev->of.node){
		of_node child=dev->of;
		const struct spmi_regulator_rail*rail;
		struct spmi_regulator*vreg;
		const char*name;
		regulator_config config;

		child.node=node;
		child.match=NULL;
		if(!of_is_enabled(&child))continue;
		if(!(name=fdt_get_name(tree,node,NULL)))RET(EINVAL);
		if(!(rail=spmi_regulator_find_rail(table,name))){
			log_error("unknown SPMI regulator %s",name);
			r=EINVAL;
			goto fail;
		}
		if(!(vreg=zalloc(sizeof(*vreg)))){
			r=ENOMEM;
			goto fail;
		}
		vreg->dev=dev;
		vreg->name=rail->name;
		vreg->base=rail->base;
		if((r=spmi_device_init_at(dev,&vreg->spmi,vreg->base))!=0){
			spmi_regulator_destroy(vreg);
			if(r==ENODEV)continue;
			goto fail;
		}
		spmi_regulator_io_init(vreg);
		r=spmi_regulator_match(vreg,rail->force_type);
		if(r){
			if(r==-ENODEV){
				log_error("unsupported SPMI regulator %s",name);
				spmi_regulator_destroy(vreg);
				continue;
			}
			r=-r;
			spmi_regulator_destroy(vreg);
			goto fail;
		}
		if(!(vreg->desc.ops=spmi_regulator_ops(vreg->ops))){
			spmi_regulator_destroy(vreg);
			continue;
		}
		vreg->desc.name=rail->name;
		vreg->desc.supply_name=rail->supply;
		vreg->desc.n_voltages=vreg->n_voltages;
		if(vreg->set_points&&vreg->set_points->count==1)
			vreg->desc.uV_step=vreg->set_points->range[0].step_uV;
		if((r=spmi_regulator_config_init(vreg,&child))){
			spmi_regulator_destroy(vreg);
			r=-r;
			goto fail;
		}
		if((r=spmi_regulator_slew_rate(vreg))){
			spmi_regulator_destroy(vreg);
			r=-r;
			goto fail;
		}
		memzero(&config,sizeof(config));
		config.dev=dev;
		config.of_node=&child;
		config.supply_of_node=&dev->of;
		config.driver_data=vreg;
		if(!(vreg->rdev=regulator_register(&vreg->desc,&config))){
			r=errno?:EIO;
			spmi_regulator_destroy(vreg);
			goto fail;
		}
		data->rails[data->count++]=vreg;
	}
	if(!data->count){
		r=ENODEV;
		goto fail;
	}
	dev_info(dev,"registered %zu Qualcomm SPMI regulators",data->count);
	return 0;
fail:
	spmi_regulator_rollback(data);
	return r;
}

int qcom_spmi_regulator_core_remove(device*dev){
	spmi_regulator_data*data=dev?dev->data:NULL;
	int r;
	if(unlikely(!data))return EINVAL;
	while(data->count){
		struct spmi_regulator*vreg=data->rails[data->count-1];
		if(vreg&&vreg->rdev){
			if((r=regulator_unregister(vreg->rdev)))return r;
			vreg->rdev=NULL;
		}
		data->rails[--data->count]=NULL;
		spmi_regulator_destroy(vreg);
	}
	data->table=NULL;
	return 0;
}
