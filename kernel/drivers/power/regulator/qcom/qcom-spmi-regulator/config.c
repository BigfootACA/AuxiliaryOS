/*
 * Copyright (C) 2026 BigfootACA <bigfoot@classfun.cn>
 * SPDX-License-Identifier: LGPL-3.0-or-later
 *
 * Qualcomm SPMI regulator device-tree configuration, adapted from Linux
 * drivers/regulator/qcom_spmi-regulator.c.
 */

#define TAG "qcom-spmi-regulator"
#include<defines.h>
#include<errno.h>
#include<stdint.h>
#include<stddef.h>
#include<stdbool.h>
#include<libfdt.h>
#include<kernel/core/of.h>
#include"spmi-regulator.h"

static int spmi_regulator_optional_u32(
	of_node*node,const char*name,uint32_t*value,bool*present
){
	fdt tree;
	int length;
	if(unlikely(!node||!name||!value||!present))return -EINVAL;
	if(!(tree=of_node_get_fdt(node)))return -ENODEV;
	if(!fdt_getprop(tree,node->node,name,&length)){
		if(length!=-FDT_ERR_NOTFOUND)return -EINVAL;
		*present=false;
		return 0;
	}
	if(length!=(int)sizeof(fdt32_t)||of_read_u32(node,name,value)<0)
		return -EINVAL;
	*present=true;
	return 0;
}

static int spmi_regulator_get_dt_config(
	struct spmi_regulator_init_data*data,of_node*node
){
	int r;
	data->pin_ctrl_enable=SPMI_REGULATOR_PIN_CTRL_ENABLE_HW_DEFAULT;
	data->pin_ctrl_hpm=SPMI_REGULATOR_PIN_CTRL_HPM_HW_DEFAULT;
	data->vs_soft_start_strength=SPMI_VS_SOFT_START_STR_HW_DEFAULT;
	if((r=spmi_regulator_optional_u32(node,"qcom,pin-ctrl-enable",
	   &data->pin_ctrl_enable,&data->have_pin_ctrl_enable)))return r;
	if((r=spmi_regulator_optional_u32(node,"qcom,pin-ctrl-hpm",
	   &data->pin_ctrl_hpm,&data->have_pin_ctrl_hpm)))return r;
	if((r=spmi_regulator_optional_u32(node,"qcom,vs-soft-start-strength",
	   &data->vs_soft_start_strength,&data->have_vs_soft_start)))return r;
	if(data->have_pin_ctrl_enable&&
	   data->pin_ctrl_enable>SPMI_REGULATOR_PIN_CTRL_ENABLE_MASK)
		return -EINVAL;
	if(data->have_pin_ctrl_hpm&&
	   data->pin_ctrl_hpm>SPMI_REGULATOR_PIN_CTRL_HPM_MASK)
		return -EINVAL;
	if(data->have_vs_soft_start&&
	   data->vs_soft_start_strength>SPMI_VS_SOFT_START_STR_HW_DEFAULT)
		return -EINVAL;
	return 0;
}

static bool spmi_regulator_has_pin_ctrl(
	enum spmi_regulator_logical_type type
){
	switch(type){
		case SPMI_REGULATOR_LOGICAL_TYPE_SMPS:
		case SPMI_REGULATOR_LOGICAL_TYPE_LDO:
		case SPMI_REGULATOR_LOGICAL_TYPE_VS:
		case SPMI_REGULATOR_LOGICAL_TYPE_ULT_LO_SMPS:
		case SPMI_REGULATOR_LOGICAL_TYPE_ULT_HO_SMPS:
		case SPMI_REGULATOR_LOGICAL_TYPE_ULT_LDO:
			return true;
		default:
			return false;
	}
}

static int spmi_regulator_init_registers(
	struct spmi_regulator*vreg,const struct spmi_regulator_init_data*data
){
	enum spmi_regulator_logical_type type=vreg->logical_type;
	uint8_t ctrl_reg[8];
	bool write=false;
	int r;
	if((data->have_pin_ctrl_enable||data->have_pin_ctrl_hpm)&&
	   spmi_regulator_has_pin_ctrl(type)){
		r=spmi_regulator_read_reg(vreg,
			SPMI_COMMON_REG_VOLTAGE_RANGE,ctrl_reg,sizeof(ctrl_reg));
		if(r)return r;
		if(data->have_pin_ctrl_enable&&
		   !(data->pin_ctrl_enable&
		     SPMI_REGULATOR_PIN_CTRL_ENABLE_HW_DEFAULT)){
			switch(type){
				case SPMI_REGULATOR_LOGICAL_TYPE_SMPS:
				case SPMI_REGULATOR_LOGICAL_TYPE_LDO:
				case SPMI_REGULATOR_LOGICAL_TYPE_VS:
					ctrl_reg[SPMI_COMMON_IDX_ENABLE]&=
						(uint8_t)~SPMI_COMMON_ENABLE_FOLLOW_ALL_MASK;
					ctrl_reg[SPMI_COMMON_IDX_ENABLE]|=
						data->pin_ctrl_enable&
						SPMI_COMMON_ENABLE_FOLLOW_ALL_MASK;
					write=true;
					break;
				default:
					break;
			}
		}
		if(data->have_pin_ctrl_hpm&&
		   !(data->pin_ctrl_hpm&SPMI_REGULATOR_PIN_CTRL_HPM_HW_DEFAULT)){
			switch(type){
				case SPMI_REGULATOR_LOGICAL_TYPE_SMPS:
				case SPMI_REGULATOR_LOGICAL_TYPE_LDO:
					ctrl_reg[SPMI_COMMON_IDX_MODE]&=
						(uint8_t)~SPMI_COMMON_MODE_FOLLOW_ALL_MASK;
					ctrl_reg[SPMI_COMMON_IDX_MODE]|=
						data->pin_ctrl_hpm&
						SPMI_COMMON_MODE_FOLLOW_ALL_MASK;
					write=true;
					break;
				case SPMI_REGULATOR_LOGICAL_TYPE_VS:
				case SPMI_REGULATOR_LOGICAL_TYPE_ULT_LO_SMPS:
				case SPMI_REGULATOR_LOGICAL_TYPE_ULT_HO_SMPS:
				case SPMI_REGULATOR_LOGICAL_TYPE_ULT_LDO:
					ctrl_reg[SPMI_COMMON_IDX_MODE]&=
						(uint8_t)~SPMI_COMMON_MODE_FOLLOW_AWAKE_MASK;
					ctrl_reg[SPMI_COMMON_IDX_MODE]|=
						data->pin_ctrl_hpm&
						SPMI_COMMON_MODE_FOLLOW_AWAKE_MASK;
					write=true;
					break;
				default:
					break;
			}
		}
		if(write&&(r=spmi_regulator_write_reg(vreg,
		   SPMI_COMMON_REG_VOLTAGE_RANGE,ctrl_reg,sizeof(ctrl_reg))))
			return r;
	}
	if(type==SPMI_REGULATOR_LOGICAL_TYPE_VS&&data->have_vs_soft_start&&
	   data->vs_soft_start_strength!=
	   SPMI_VS_SOFT_START_STR_HW_DEFAULT&&
	   (r=spmi_regulator_update_reg(vreg,SPMI_VS_REG_SOFT_START,
	   SPMI_VS_SOFT_START_SEL_MASK,(uint8_t)data->vs_soft_start_strength)))
		return r;
	return 0;
}

static int spmi_regulator_apply_pull_down(
	struct spmi_regulator*vreg,of_node*node
){
	uint16_t reg;
	if(!of_read_bool(node,"regulator-pull-down"))return 0;
	switch(vreg->logical_type){
		case SPMI_REGULATOR_LOGICAL_TYPE_SMPS:
		case SPMI_REGULATOR_LOGICAL_TYPE_LDO:
		case SPMI_REGULATOR_LOGICAL_TYPE_LN_LDO:
		case SPMI_REGULATOR_LOGICAL_TYPE_VS:
		case SPMI_REGULATOR_LOGICAL_TYPE_FTSMPS:
		case SPMI_REGULATOR_LOGICAL_TYPE_ULT_LO_SMPS:
		case SPMI_REGULATOR_LOGICAL_TYPE_ULT_HO_SMPS:
		case SPMI_REGULATOR_LOGICAL_TYPE_ULT_LDO:
		case SPMI_REGULATOR_LOGICAL_TYPE_FTSMPS426:
			reg=SPMI_COMMON_REG_PULL_DOWN;
			break;
		case SPMI_REGULATOR_LOGICAL_TYPE_HFSMPS:
		case SPMI_REGULATOR_LOGICAL_TYPE_FTSMPS3:
			reg=SPMI_HFSMPS_REG_PULL_DOWN;
			break;
		default:
			return 0;
	}
	return spmi_regulator_update_reg(vreg,reg,
		SPMI_COMMON_PULL_DOWN_ENABLE_MASK,
		SPMI_COMMON_PULL_DOWN_ENABLE_MASK);
}

static int spmi_regulator_apply_soft_start(
	struct spmi_regulator*vreg,of_node*node
){
	if(!of_read_bool(node,"regulator-soft-start"))return 0;
	switch(vreg->logical_type){
		case SPMI_REGULATOR_LOGICAL_TYPE_LDO:
		case SPMI_REGULATOR_LOGICAL_TYPE_ULT_LDO:
		case SPMI_REGULATOR_LOGICAL_TYPE_VS:
			break;
		default:
			return 0;
	}
	return spmi_regulator_update_reg(vreg,SPMI_COMMON_REG_SOFT_START,
		SPMI_LDO_SOFT_START_ENABLE_MASK,
		SPMI_LDO_SOFT_START_ENABLE_MASK);
}

int spmi_regulator_config_init(struct spmi_regulator*vreg,of_node*node){
	struct spmi_regulator_init_data data;
	int r;
	if(unlikely(!vreg||!node))return -EINVAL;
	if((r=spmi_regulator_get_dt_config(&data,node)))return r;
	if((r=spmi_regulator_init_registers(vreg,&data)))return r;
	if((r=spmi_regulator_apply_pull_down(vreg,node)))return r;
	return spmi_regulator_apply_soft_start(vreg,node);
}
