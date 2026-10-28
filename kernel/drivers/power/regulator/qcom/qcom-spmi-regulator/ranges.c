/*
 * Copyright (C) 2026 BigfootACA <bigfoot@classfun.cn>
 * SPDX-License-Identifier: LGPL-3.0-or-later
 *
 * Qualcomm SPMI regulator type, revision and voltage range tables,
 * adapted from Linux drivers/regulator/qcom_spmi-regulator.c.
 */

#define TAG "qcom-spmi-regulator"
#include<defines.h>
#include<errno.h>
#include<stdint.h>
#include<stddef.h>
#include<stdbool.h>
#include<kernel/core/log.h>
#include"spmi-regulator.h"

#define SPMI_VOLTAGE_RANGE(_range_sel,_min_uV,_set_point_min_uV, \
	_set_point_max_uV,_max_uV,_step_uV) \
	{ \
		.min_uV=_min_uV, \
		.max_uV=_max_uV, \
		.set_point_min_uV=_set_point_min_uV, \
		.set_point_max_uV=_set_point_max_uV, \
		.step_uV=_step_uV, \
		.range_sel=_range_sel, \
		.n_voltages=(_set_point_max_uV? \
			((_set_point_max_uV-_set_point_min_uV)/_step_uV)+1:0), \
	}

#define DEFINE_SPMI_SET_POINTS(name) \
const struct spmi_voltage_set_points name##_set_points={ \
	.range=name##_ranges, \
	.count=ARRAY_SIZE(name##_ranges), \
}

#define SPMI_VREG(_type,_subtype,_rev_min,_rev_max,_logical,_ops,_points,_hpm) \
	{ \
		.type=SPMI_REGULATOR_TYPE_##_type, \
		.subtype=SPMI_REGULATOR_SUBTYPE_##_subtype, \
		.revision_min=_rev_min, \
		.revision_max=_rev_max, \
		.logical_type=SPMI_REGULATOR_LOGICAL_TYPE_##_logical, \
		.ops=SPMI_REGULATOR_OPS_##_ops, \
		.set_points=&_points##_set_points, \
		.hpm_min_load=_hpm, \
	}

#define SPMI_VREG_VS(_subtype,_rev_min,_rev_max) \
	{ \
		.type=SPMI_REGULATOR_TYPE_VS, \
		.subtype=SPMI_REGULATOR_SUBTYPE_##_subtype, \
		.revision_min=_rev_min, \
		.revision_max=_rev_max, \
		.logical_type=SPMI_REGULATOR_LOGICAL_TYPE_VS, \
		.ops=SPMI_REGULATOR_OPS_VS, \
	}

static const struct spmi_voltage_range pldo_ranges[]={
	SPMI_VOLTAGE_RANGE(2, 750000, 750000, 1537500, 1537500, 12500),
	SPMI_VOLTAGE_RANGE(3, 1500000, 1550000, 3075000, 3075000, 25000),
	SPMI_VOLTAGE_RANGE(4, 1750000, 3100000, 4900000, 4900000, 50000),
};

static const struct spmi_voltage_range nldo1_ranges[]={
	SPMI_VOLTAGE_RANGE(2, 750000, 750000, 1537500, 1537500, 12500),
};

static const struct spmi_voltage_range nldo2_ranges[]={
	SPMI_VOLTAGE_RANGE(0, 375000, 0, 0, 1537500, 12500),
	SPMI_VOLTAGE_RANGE(1, 375000, 375000, 768750, 768750, 6250),
	SPMI_VOLTAGE_RANGE(2, 750000, 775000, 1537500, 1537500, 12500),
};

static const struct spmi_voltage_range nldo3_ranges[]={
	SPMI_VOLTAGE_RANGE(0, 375000, 375000, 1537500, 1537500, 12500),
	SPMI_VOLTAGE_RANGE(1, 375000, 0, 0, 1537500, 12500),
	SPMI_VOLTAGE_RANGE(2, 750000, 0, 0, 1537500, 12500),
};

static const struct spmi_voltage_range ln_ldo_ranges[]={
	SPMI_VOLTAGE_RANGE(1, 690000, 690000, 1110000, 1110000, 60000),
	SPMI_VOLTAGE_RANGE(0, 1380000, 1380000, 2220000, 2220000, 120000),
};

static const struct spmi_voltage_range smps_ranges[]={
	SPMI_VOLTAGE_RANGE(0, 375000, 375000, 1562500, 1562500, 12500),
	SPMI_VOLTAGE_RANGE(1, 1550000, 1575000, 3125000, 3125000, 25000),
};

static const struct spmi_voltage_range ftsmps_ranges[]={
	SPMI_VOLTAGE_RANGE(0, 0, 350000, 1275000, 1275000, 5000),
	SPMI_VOLTAGE_RANGE(1, 0, 1280000, 2040000, 2040000, 10000),
};

static const struct spmi_voltage_range ftsmps2p5_ranges[]={
	SPMI_VOLTAGE_RANGE(0, 80000, 350000, 1355000, 1355000, 5000),
	SPMI_VOLTAGE_RANGE(1, 160000, 1360000, 2200000, 2200000, 10000),
};

static const struct spmi_voltage_range ftsmps426_ranges[]={
	SPMI_VOLTAGE_RANGE(0, 0, 320000, 1352000, 1352000, 4000),
};

static const struct spmi_voltage_range boost_ranges[]={
	SPMI_VOLTAGE_RANGE(0, 4000000, 4000000, 5550000, 5550000, 50000),
};

static const struct spmi_voltage_range boost_byp_ranges[]={
	SPMI_VOLTAGE_RANGE(0, 2500000, 2500000, 5200000, 5650000, 50000),
};

static const struct spmi_voltage_range ult_lo_smps_ranges[]={
	SPMI_VOLTAGE_RANGE(0, 375000, 375000, 1562500, 1562500, 12500),
	SPMI_VOLTAGE_RANGE(1, 750000, 0, 0, 1525000, 25000),
};

static const struct spmi_voltage_range ult_ho_smps_ranges[]={
	SPMI_VOLTAGE_RANGE(0, 1550000, 1550000, 2325000, 2325000, 25000),
};

static const struct spmi_voltage_range ult_nldo_ranges[]={
	SPMI_VOLTAGE_RANGE(0, 375000, 375000, 1537500, 1537500, 12500),
};

static const struct spmi_voltage_range ult_pldo_ranges[]={
	SPMI_VOLTAGE_RANGE(0, 1750000, 1750000, 3337500, 3337500, 12500),
};

static const struct spmi_voltage_range pldo660_ranges[]={
	SPMI_VOLTAGE_RANGE(0, 1504000, 1504000, 3544000, 3544000, 8000),
};

static const struct spmi_voltage_range nldo660_ranges[]={
	SPMI_VOLTAGE_RANGE(0, 320000, 320000, 1304000, 1304000, 8000),
};

static const struct spmi_voltage_range ht_lvpldo_ranges[]={
	SPMI_VOLTAGE_RANGE(0, 1504000, 1504000, 2000000, 2000000, 8000),
};

static const struct spmi_voltage_range ht_nldo_ranges[]={
	SPMI_VOLTAGE_RANGE(0, 312000, 312000, 1304000, 1304000, 8000),
};

static const struct spmi_voltage_range hfs430_ranges[]={
	SPMI_VOLTAGE_RANGE(0, 320000, 320000, 2040000, 2040000, 8000),
};

static const struct spmi_voltage_range ht_p150_ranges[]={
	SPMI_VOLTAGE_RANGE(0, 1616000, 1616000, 3304000, 3304000, 8000),
};

static const struct spmi_voltage_range ht_p600_ranges[]={
	SPMI_VOLTAGE_RANGE(0, 1704000, 1704000, 1896000, 1896000, 8000),
};

static const struct spmi_voltage_range nldo_510_ranges[]={
	SPMI_VOLTAGE_RANGE(0, 320000, 320000, 1304000, 1304000, 8000),
};

static const struct spmi_voltage_range ftsmps510_ranges[]={
	SPMI_VOLTAGE_RANGE(0, 300000, 300000, 1372000, 1372000, 4000),
};

static DEFINE_SPMI_SET_POINTS(pldo);
static DEFINE_SPMI_SET_POINTS(nldo1);
static DEFINE_SPMI_SET_POINTS(nldo2);
static DEFINE_SPMI_SET_POINTS(nldo3);
static DEFINE_SPMI_SET_POINTS(ln_ldo);
static DEFINE_SPMI_SET_POINTS(smps);
static DEFINE_SPMI_SET_POINTS(ftsmps);
static DEFINE_SPMI_SET_POINTS(ftsmps2p5);
static DEFINE_SPMI_SET_POINTS(ftsmps426);
static DEFINE_SPMI_SET_POINTS(boost);
static DEFINE_SPMI_SET_POINTS(boost_byp);
static DEFINE_SPMI_SET_POINTS(ult_lo_smps);
static DEFINE_SPMI_SET_POINTS(ult_ho_smps);
static DEFINE_SPMI_SET_POINTS(ult_nldo);
static DEFINE_SPMI_SET_POINTS(ult_pldo);
static DEFINE_SPMI_SET_POINTS(pldo660);
static DEFINE_SPMI_SET_POINTS(nldo660);
static DEFINE_SPMI_SET_POINTS(ht_lvpldo);
static DEFINE_SPMI_SET_POINTS(ht_nldo);
static DEFINE_SPMI_SET_POINTS(hfs430);
static DEFINE_SPMI_SET_POINTS(ht_p150);
static DEFINE_SPMI_SET_POINTS(ht_p600);
static DEFINE_SPMI_SET_POINTS(nldo_510);
static DEFINE_SPMI_SET_POINTS(ftsmps510);

static const struct spmi_regulator_mapping supported_regulators[]={
	SPMI_VREG(LDO,HT_P600,0,SPMI_REG_REV_INF,HFS430,HFS430,ht_p600,10000),
	SPMI_VREG(LDO,HT_P150,0,SPMI_REG_REV_INF,HFS430,HFS430,ht_p150,10000),
	SPMI_VREG(BUCK,GP_CTL,0,SPMI_REG_REV_INF,SMPS,SMPS,smps,100000),
	SPMI_VREG(BUCK,HFS430,0,3,HFS430,HFS430,hfs430,10000),
	SPMI_VREG(BUCK,HFSMPS_510,4,SPMI_REG_REV_INF,HFSMPS,HFSMPS,hfs430,100000),
	SPMI_VREG(LDO,N300,0,SPMI_REG_REV_INF,LDO,LDO,nldo1,10000),
	SPMI_VREG(LDO,N600,0,0,LDO,LDO,nldo2,10000),
	SPMI_VREG(LDO,N1200,0,0,LDO,LDO,nldo2,10000),
	SPMI_VREG(LDO,N600,1,SPMI_REG_REV_INF,LDO,LDO,nldo3,10000),
	SPMI_VREG(LDO,N1200,1,SPMI_REG_REV_INF,LDO,LDO,nldo3,10000),
	SPMI_VREG(LDO,N600_ST,0,0,LDO,LDO,nldo2,10000),
	SPMI_VREG(LDO,N1200_ST,0,0,LDO,LDO,nldo2,10000),
	SPMI_VREG(LDO,N600_ST,1,SPMI_REG_REV_INF,LDO,LDO,nldo3,10000),
	SPMI_VREG(LDO,N1200_ST,1,SPMI_REG_REV_INF,LDO,LDO,nldo3,10000),
	SPMI_VREG(LDO,P50,0,SPMI_REG_REV_INF,LDO,LDO,pldo,5000),
	SPMI_VREG(LDO,P150,0,SPMI_REG_REV_INF,LDO,LDO,pldo,10000),
	SPMI_VREG(LDO,P300,0,SPMI_REG_REV_INF,LDO,LDO,pldo,10000),
	SPMI_VREG(LDO,P600,0,SPMI_REG_REV_INF,LDO,LDO,pldo,10000),
	SPMI_VREG(LDO,P1200,0,SPMI_REG_REV_INF,LDO,LDO,pldo,10000),
	SPMI_VREG(LDO,LN,0,SPMI_REG_REV_INF,LN_LDO,LN_LDO,ln_ldo,0),
	SPMI_VREG(LDO,LV_P50,0,SPMI_REG_REV_INF,LDO,LDO,pldo,5000),
	SPMI_VREG(LDO,LV_P150,0,SPMI_REG_REV_INF,LDO,LDO,pldo,10000),
	SPMI_VREG(LDO,LV_P300,0,SPMI_REG_REV_INF,LDO,LDO,pldo,10000),
	SPMI_VREG(LDO,LV_P600,0,SPMI_REG_REV_INF,LDO,LDO,pldo,10000),
	SPMI_VREG(LDO,LV_P1200,0,SPMI_REG_REV_INF,LDO,LDO,pldo,10000),
	SPMI_VREG(LDO,HT_N300_ST,0,SPMI_REG_REV_INF,FTSMPS426,FTSMPS426,ht_nldo,30000),
	SPMI_VREG(LDO,HT_N600_ST,0,SPMI_REG_REV_INF,FTSMPS426,FTSMPS426,ht_nldo,30000),
	SPMI_VREG(LDO,HT_N1200_ST,0,SPMI_REG_REV_INF,FTSMPS426,FTSMPS426,ht_nldo,30000),
	SPMI_VREG(LDO,HT_LVP150,0,SPMI_REG_REV_INF,FTSMPS426,FTSMPS426,ht_lvpldo,10000),
	SPMI_VREG(LDO,HT_LVP300,0,SPMI_REG_REV_INF,FTSMPS426,FTSMPS426,ht_lvpldo,10000),
	SPMI_VREG(LDO,L660_N300_ST,0,SPMI_REG_REV_INF,FTSMPS426,FTSMPS426,nldo660,10000),
	SPMI_VREG(LDO,L660_N600_ST,0,SPMI_REG_REV_INF,FTSMPS426,FTSMPS426,nldo660,10000),
	SPMI_VREG(LDO,L660_P50,0,SPMI_REG_REV_INF,FTSMPS426,FTSMPS426,pldo660,10000),
	SPMI_VREG(LDO,L660_P150,0,SPMI_REG_REV_INF,FTSMPS426,FTSMPS426,pldo660,10000),
	SPMI_VREG(LDO,L660_P600,0,SPMI_REG_REV_INF,FTSMPS426,FTSMPS426,pldo660,10000),
	SPMI_VREG(LDO,L660_LVP150,0,SPMI_REG_REV_INF,FTSMPS426,FTSMPS426,ht_lvpldo,10000),
	SPMI_VREG(LDO,L660_LVP600,0,SPMI_REG_REV_INF,FTSMPS426,FTSMPS426,ht_lvpldo,10000),
	SPMI_VREG_VS(LV100,0,SPMI_REG_REV_INF),
	SPMI_VREG_VS(LV300,0,SPMI_REG_REV_INF),
	SPMI_VREG_VS(MV300,0,SPMI_REG_REV_INF),
	SPMI_VREG_VS(MV500,0,SPMI_REG_REV_INF),
	SPMI_VREG_VS(HDMI,0,SPMI_REG_REV_INF),
	SPMI_VREG_VS(OTG,0,SPMI_REG_REV_INF),
	SPMI_VREG(BOOST,5V_BOOST,0,SPMI_REG_REV_INF,BOOST,BOOST,boost,0),
	SPMI_VREG(FTS,FTS_CTL,0,SPMI_REG_REV_INF,FTSMPS,FTSMPS,ftsmps,100000),
	SPMI_VREG(FTS,FTS2p5_CTL,0,SPMI_REG_REV_INF,FTSMPS,FTSMPS,ftsmps2p5,100000),
	SPMI_VREG(FTS,FTS426_CTL,0,SPMI_REG_REV_INF,FTSMPS426,FTSMPS426,ftsmps426,100000),
	SPMI_VREG(BOOST_BYP,BB_2A,0,SPMI_REG_REV_INF,BOOST_BYP,BOOST,boost_byp,0),
	SPMI_VREG(ULT_BUCK,ULT_HF_CTL1,0,SPMI_REG_REV_INF,ULT_LO_SMPS,ULT_LO_SMPS,ult_lo_smps,100000),
	SPMI_VREG(ULT_BUCK,ULT_HF_CTL2,0,SPMI_REG_REV_INF,ULT_LO_SMPS,ULT_LO_SMPS,ult_lo_smps,100000),
	SPMI_VREG(ULT_BUCK,ULT_HF_CTL3,0,SPMI_REG_REV_INF,ULT_LO_SMPS,ULT_LO_SMPS,ult_lo_smps,100000),
	SPMI_VREG(ULT_BUCK,ULT_HF_CTL4,0,SPMI_REG_REV_INF,ULT_HO_SMPS,ULT_HO_SMPS,ult_ho_smps,100000),
	SPMI_VREG(ULT_LDO,N300_ST,0,SPMI_REG_REV_INF,ULT_LDO,ULT_LDO,ult_nldo,10000),
	SPMI_VREG(ULT_LDO,N600_ST,0,SPMI_REG_REV_INF,ULT_LDO,ULT_LDO,ult_nldo,10000),
	SPMI_VREG(ULT_LDO,N900_ST,0,SPMI_REG_REV_INF,ULT_LDO,ULT_LDO,ult_nldo,10000),
	SPMI_VREG(ULT_LDO,N1200_ST,0,SPMI_REG_REV_INF,ULT_LDO,ULT_LDO,ult_nldo,10000),
	SPMI_VREG(ULT_LDO,LV_P50,0,SPMI_REG_REV_INF,ULT_LDO,ULT_LDO,ult_pldo,10000),
	SPMI_VREG(ULT_LDO,LV_P150,0,SPMI_REG_REV_INF,ULT_LDO,ULT_LDO,ult_pldo,10000),
	SPMI_VREG(ULT_LDO,LV_P300,0,SPMI_REG_REV_INF,ULT_LDO,ULT_LDO,ult_pldo,10000),
	SPMI_VREG(ULT_LDO,LV_P450,0,SPMI_REG_REV_INF,ULT_LDO,ULT_LDO,ult_pldo,10000),
	SPMI_VREG(ULT_LDO,P600,0,SPMI_REG_REV_INF,ULT_LDO,ULT_LDO,ult_pldo,10000),
	SPMI_VREG(ULT_LDO,P300,0,SPMI_REG_REV_INF,ULT_LDO,ULT_LDO,ult_pldo,10000),
	SPMI_VREG(ULT_LDO,P150,0,SPMI_REG_REV_INF,ULT_LDO,ULT_LDO,ult_pldo,10000),
	SPMI_VREG(ULT_LDO,P50,0,SPMI_REG_REV_INF,ULT_LDO,ULT_LDO,ult_pldo,5000),
	SPMI_VREG(LDO,LV_P150_510,0,SPMI_REG_REV_INF,LDO_510,HFSMPS,ht_lvpldo,10000),
	SPMI_VREG(LDO,LV_P300_510,0,SPMI_REG_REV_INF,LDO_510,HFSMPS,ht_lvpldo,10000),
	SPMI_VREG(LDO,LV_P600_510,0,SPMI_REG_REV_INF,LDO_510,HFSMPS,ht_lvpldo,10000),
	SPMI_VREG(LDO,MV_P50_510,0,SPMI_REG_REV_INF,LDO_510,HFSMPS,pldo660,10000),
	SPMI_VREG(LDO,MV_P150_510,0,SPMI_REG_REV_INF,LDO_510,HFSMPS,pldo660,10000),
	SPMI_VREG(LDO,MV_P600_510,0,SPMI_REG_REV_INF,LDO_510,HFSMPS,pldo660,10000),
	SPMI_VREG(LDO,N300_510,0,SPMI_REG_REV_INF,LDO_510,HFSMPS,nldo_510,10000),
	SPMI_VREG(LDO,N600_510,0,SPMI_REG_REV_INF,LDO_510,HFSMPS,nldo_510,10000),
	SPMI_VREG(LDO,N1200_510,0,SPMI_REG_REV_INF,LDO_510,HFSMPS,nldo_510,10000),
	SPMI_VREG(FTS,FTSMPS_510,0,SPMI_REG_REV_INF,FTSMPS3,HFSMPS,ftsmps510,100000),
};

const struct spmi_regulator_mapping*spmi_regulator_mappings=supported_regulators;
const size_t spmi_regulator_mapping_count=ARRAY_SIZE(supported_regulators);

static int spmi_regulator_err(int r){
	return r<0?r:-r;
}

int spmi_regulator_read_reg(
	struct spmi_regulator*vreg,uint16_t addr,uint8_t*buf,size_t len
){
	uint32_t absolute;
	int r;
	if(unlikely(!vreg||!vreg->io.read||!buf||!len))return -EINVAL;
	if(len>UINT16_MAX)return -EINVAL;
	absolute=(uint32_t)vreg->base+addr;
	if(absolute+len-1>UINT16_MAX)return -ERANGE;
	r=vreg->io.read(vreg->io.ctx,(uint16_t)absolute,buf,len);
	return spmi_regulator_err(r);
}

const struct spmi_regulator_mapping*spmi_regulator_find_mapping(
	uint8_t type,uint8_t subtype,uint32_t revision
){
	for(size_t i=0;i<spmi_regulator_mapping_count;i++){
		const struct spmi_regulator_mapping*m=&spmi_regulator_mappings[i];
		if((uint8_t)m->type!=type||(uint8_t)m->subtype!=subtype)continue;
		if(revision<m->revision_min||revision>m->revision_max)continue;
		return m;
	}
	return NULL;
}

unsigned spmi_regulator_set_points_count(
	const struct spmi_voltage_set_points*points
){
	unsigned count=0;
	if(!points||!points->range)return 0;
	for(unsigned i=0;i<points->count;i++)count+=points->range[i].n_voltages;
	return count;
}

int spmi_regulator_match(struct spmi_regulator*vreg,uint16_t force_type){
	const struct spmi_regulator_mapping*mapping;
	uint8_t version[SPMI_COMMON_REG_SUBTYPE-SPMI_COMMON_REG_DIG_MAJOR_REV+1];
	uint8_t type,subtype;
	uint32_t revision;
	int r;
	if(unlikely(!vreg))return -EINVAL;
	r=spmi_regulator_read_reg(vreg,SPMI_COMMON_REG_DIG_MAJOR_REV,
		version,sizeof(version));
	if(r)return r;
	revision=version[SPMI_COMMON_REG_DIG_MAJOR_REV-
		SPMI_COMMON_REG_DIG_MAJOR_REV];
	if(!force_type){
		type=version[SPMI_COMMON_REG_TYPE-SPMI_COMMON_REG_DIG_MAJOR_REV];
		subtype=version[SPMI_COMMON_REG_SUBTYPE-
			SPMI_COMMON_REG_DIG_MAJOR_REV];
	}else{
		type=(uint8_t)(force_type>>8);
		subtype=(uint8_t)force_type;
	}
	mapping=spmi_regulator_find_mapping(type,subtype,revision);
	if(!mapping){
		log_error("unsupported regulator %s type=0x%02x subtype=0x%02x rev=0x%02x",
			vreg->name?vreg->name:"? ",type,subtype,revision);
		return -ENODEV;
	}
	vreg->logical_type=mapping->logical_type;
	vreg->ops=mapping->ops;
	vreg->set_points=mapping->set_points;
	vreg->hpm_min_load=mapping->hpm_min_load;
	vreg->n_voltages=spmi_regulator_set_points_count(mapping->set_points);
	return 0;
}

int spmi_regulator_find_range(
	struct spmi_regulator*vreg,const struct spmi_voltage_range**range
){
	uint8_t range_sel;
	int r;
	if(unlikely(!vreg||!range||!vreg->set_points||!vreg->set_points->range))
		return -EINVAL;
	r=spmi_regulator_read_reg(vreg,SPMI_COMMON_REG_VOLTAGE_RANGE,
		&range_sel,1);
	if(r)return r;
	*range=NULL;
	for(unsigned i=0;i<vreg->set_points->count;i++)
		if(vreg->set_points->range[i].range_sel==range_sel){
			*range=&vreg->set_points->range[i];
			return 0;
		}
	return 0;
}

int spmi_regulator_list_voltage(
	const struct spmi_regulator*vreg,unsigned selector
){
	if(unlikely(!vreg||!vreg->set_points||!vreg->set_points->range))
		return -EINVAL;
	if(selector>=vreg->n_voltages)return -EINVAL;
	for(unsigned i=0;i<vreg->set_points->count;i++){
		const struct spmi_voltage_range*r=&vreg->set_points->range[i];
		if(selector<r->n_voltages)
			return (int)((int64_t)selector*r->step_uV+
				r->set_point_min_uV);
		selector-=r->n_voltages;
	}
	return -EINVAL;
}

int spmi_regulator_sw_selector_to_hw(
	const struct spmi_regulator*vreg,unsigned selector,
	uint8_t*range_sel,uint8_t*voltage_sel
){
	if(unlikely(!vreg||!vreg->set_points||!vreg->set_points->range||
	    !range_sel||!voltage_sel))return -EINVAL;
	for(unsigned i=0;i<vreg->set_points->count;i++){
		const struct spmi_voltage_range*r=&vreg->set_points->range[i];
		int offset;
		if(selector>=r->n_voltages){
			selector-=r->n_voltages;
			continue;
		}
		if(r->step_uV<=0)return -EINVAL;
		offset=r->set_point_min_uV-r->min_uV;
		if(offset<0||offset%r->step_uV)return -EINVAL;
		offset/=r->step_uV;
		if(offset+(int)selector>UINT8_MAX)return -ERANGE;
		*range_sel=r->range_sel;
		*voltage_sel=(uint8_t)(offset+(int)selector);
		return 0;
	}
	return -EINVAL;
}

int spmi_regulator_hw_selector_to_sw(
	const struct spmi_regulator*vreg,uint8_t hw_sel,
	const struct spmi_voltage_range*range
){
	unsigned sw_sel=0;
	if(unlikely(!vreg||!vreg->set_points||!vreg->set_points->range||!range))
		return -EINVAL;
	if(!range->n_voltages||range->step_uV<=0)return -EINVAL;
	for(unsigned i=0;i<vreg->set_points->count;i++){
		const struct spmi_voltage_range*r=&vreg->set_points->range[i];
		int offset,max_hw_sel;
		if(r!=range){
			sw_sel+=r->n_voltages;
			continue;
		}
		offset=r->set_point_min_uV-r->min_uV;
		if(offset<0||offset%r->step_uV)return -EINVAL;
		offset/=r->step_uV;
		max_hw_sel=(r->set_point_max_uV-r->min_uV)/r->step_uV;
		if(hw_sel<offset||hw_sel>max_hw_sel)return -EINVAL;
		return (int)(sw_sel+hw_sel-offset);
	}
	return -EINVAL;
}

static int spmi_regulator_select_voltage(
	struct spmi_regulator*vreg,int min_uV,int max_uV
){
	const struct spmi_voltage_set_points*points;
	const struct spmi_voltage_range*range;
	int lim_min_uV,lim_max_uV,range_max_uV;
	int uV=min_uV,range_id,voltage_sel,selector;
	unsigned offset,total;
	if(unlikely(!vreg||!vreg->set_points)||max_uV<min_uV)return -EINVAL;
	points=vreg->set_points;
	if(!points->range||!points->count)return -EINVAL;
	lim_min_uV=points->range[0].set_point_min_uV;
	lim_max_uV=points->range[points->count-1].set_point_max_uV;
	if(uV<lim_min_uV&&max_uV>=lim_min_uV)uV=lim_min_uV;
	if(uV<lim_min_uV||uV>lim_max_uV)return -EINVAL;
	for(range_id=(int)points->count-1;range_id>0;range_id--){
		range_max_uV=points->range[range_id-1].set_point_max_uV;
		if(uV>range_max_uV&&range_max_uV>0)break;
	}
	range=&points->range[range_id];
	if(range->step_uV<=0)return -EINVAL;
	offset=uV>range->min_uV?(unsigned)(uV-range->min_uV):0;
	voltage_sel=(int)((offset+range->step_uV-1)/range->step_uV);
	uV=voltage_sel*range->step_uV+range->min_uV;
	if(uV>max_uV||uV<range->set_point_min_uV||uV>range->set_point_max_uV)
		return -EINVAL;
	selector=0;
	for(int i=0;i<range_id;i++)selector+=points->range[i].n_voltages;
	selector+=(uV-range->set_point_min_uV)/range->step_uV;
	total=spmi_regulator_set_points_count(points);
	if(selector<0||(unsigned)selector>=total)return -EINVAL;
	return selector;
}

static int spmi_regulator_select_voltage_same_range(
	struct spmi_regulator*vreg,int min_uV,int max_uV
){
	const struct spmi_voltage_range*range;
	int uV=min_uV,selector=0;
	bool found=false;
	{
		int ret=spmi_regulator_find_range(vreg,&range);
		if(ret)return ret;
	}
	if(!range)goto different_range;
	if(range->step_uV<=0||!range->n_voltages)goto different_range;
	if(uV<range->min_uV&&max_uV>=range->min_uV)uV=range->min_uV;
	if(uV<range->min_uV||uV>range->max_uV)goto different_range;
	uV=(int)(((unsigned)(uV-range->min_uV)+range->step_uV-1)/
		range->step_uV)*range->step_uV+range->min_uV;
	if(uV>max_uV)goto different_range;
	for(unsigned i=0;i<vreg->set_points->count;i++){
		const struct spmi_voltage_range*r=&vreg->set_points->range[i];
		if(!r->n_voltages||r->step_uV<=0)continue;
		if(uV>=r->set_point_min_uV&&uV<=r->set_point_max_uV){
			selector+=(uV-r->set_point_min_uV)/r->step_uV;
			found=true;
			break;
		}
		selector+=r->n_voltages;
	}
	if(found&&(unsigned)selector<vreg->n_voltages)return selector;
different_range:
	return spmi_regulator_select_voltage(vreg,min_uV,max_uV);
}

int spmi_regulator_map_voltage(
	struct spmi_regulator*vreg,int min_uV,int max_uV
){
	if(unlikely(!vreg||!vreg->set_points)||min_uV<0||max_uV<min_uV)
		return -EINVAL;
	return spmi_regulator_select_voltage_same_range(vreg,min_uV,max_uV);
}

int spmi_regulator_slew_rate(struct spmi_regulator*vreg){
	const struct spmi_voltage_range*range;
	int r,slew,step,delay,clock,step_delay;
	uint8_t reg;
	if(unlikely(!vreg||!vreg->set_points||!vreg->set_points->range))
		return -EINVAL;
	switch(vreg->logical_type){
	case SPMI_REGULATOR_LOGICAL_TYPE_SMPS:
	case SPMI_REGULATOR_LOGICAL_TYPE_FTSMPS:
	case SPMI_REGULATOR_LOGICAL_TYPE_ULT_LO_SMPS:
	case SPMI_REGULATOR_LOGICAL_TYPE_ULT_HO_SMPS:
		r=spmi_regulator_read_reg(vreg,SPMI_COMMON_REG_STEP_CTRL,&reg,1);
		if(r)return r;
		r=spmi_regulator_find_range(vreg,&range);
		if(r)return r;
		if(!range)return -EINVAL;
		if(range->step_uV<=0)return -EINVAL;
		step=(reg&SPMI_FTSMPS_STEP_CTRL_STEP_MASK)>>
			SPMI_FTSMPS_STEP_CTRL_STEP_SHIFT;
		delay=(reg&SPMI_FTSMPS_STEP_CTRL_DELAY_MASK)>>
			SPMI_FTSMPS_STEP_CTRL_DELAY_SHIFT;
		step_delay=vreg->logical_type==SPMI_REGULATOR_LOGICAL_TYPE_FTSMPS?
			SPMI_FTSMPS_STEP_DELAY:SPMI_DEFAULT_STEP_DELAY;
		slew=SPMI_FTSMPS_CLOCK_RATE*range->step_uV*(1<<step);
		slew/=1000*(step_delay<<delay);
		slew*=SPMI_FTSMPS_STEP_MARGIN_NUM;
		slew/=SPMI_FTSMPS_STEP_MARGIN_DEN;
		break;
	case SPMI_REGULATOR_LOGICAL_TYPE_FTSMPS426:
	case SPMI_REGULATOR_LOGICAL_TYPE_HFS430:
		r=spmi_regulator_read_reg(vreg,SPMI_COMMON_REG_STEP_CTRL,&reg,1);
		if(r)return r;
		clock=vreg->logical_type==SPMI_REGULATOR_LOGICAL_TYPE_HFS430?
			SPMI_HFS430_CLOCK_RATE:SPMI_FTSMPS426_CLOCK_RATE;
		delay=(reg&SPMI_FTSMPS426_STEP_CTRL_DELAY_MASK)>>
			SPMI_FTSMPS426_STEP_CTRL_DELAY_SHIFT;
		slew=clock*vreg->set_points->range[0].step_uV;
		slew/=1000*(SPMI_FTSMPS426_STEP_DELAY<<delay);
		slew*=SPMI_FTSMPS426_STEP_MARGIN_NUM;
		slew/=SPMI_FTSMPS426_STEP_MARGIN_DEN;
		break;
	case SPMI_REGULATOR_LOGICAL_TYPE_HFSMPS:
	case SPMI_REGULATOR_LOGICAL_TYPE_FTSMPS3:
		r=spmi_regulator_read_reg(vreg,SPMI_HFSMPS_REG_STEP_CTRL,&reg,1);
		if(r)return r;
		delay=(reg&SPMI_FTSMPS426_STEP_CTRL_DELAY_MASK)>>
			SPMI_FTSMPS426_STEP_CTRL_DELAY_SHIFT;
		slew=SPMI_HFSMPS_SLEW_RATE_38p4>>delay;
		break;
	default:
		return 0;
	}
	vreg->slew_rate=slew>0?slew:1;
	return 0;
}

int spmi_regulator_ramp_time_us(
	const struct spmi_regulator*vreg,int old_selector,int new_selector,
	uint64_t*delay_us
){
	int old_uV,new_uV;
	if(unlikely(!vreg||!delay_us))return -EINVAL;
	*delay_us=0;
	if((old_uV=spmi_regulator_list_voltage(vreg,old_selector))<0)
		return old_uV;
	if((new_uV=spmi_regulator_list_voltage(vreg,new_selector))<0)
		return new_uV;
	if(new_uV<=old_uV||vreg->slew_rate<=0)return 0;
	*delay_us=((uint64_t)(new_uV-old_uV)+
		(uint64_t)vreg->slew_rate-1)/(uint64_t)vreg->slew_rate;
	return 0;
}
