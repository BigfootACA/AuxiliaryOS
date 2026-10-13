/*
 * Copyright (C) 2026 BigfootACA <bigfoot@classfun.cn>
 * SPDX-License-Identifier: LGPL-3.0-or-later
 */

#define TAG "qcom-rpmh-regulator"
#include"qcom-rpmh-regulator.h"
#include"qcom-rpmh-regulator-hw.h"
#include"qcom-rpmh-regulator-legacy.h"
#include"qcom-rpmh-regulator-pm8150.h"
#include"qcom-rpmh-regulator-pm8350.h"
#include"qcom-rpmh-regulator-pmc.h"
#include"qcom-rpmh-regulator-pmx.h"
#include"qcom-rpmh-regulator-pm7.h"
#include"qcom-rpmh-regulator-pm660.h"

struct resource_name_formats{
	const char*rsc_name_fmt;
	const char*rsc_name_fmt1;
};

static const struct resource_name_formats vreg_rsc_name_lookup[NUM_REGULATOR_TYPES]={
	[SMPS]={"S%d%s","smp%s%d"},
	[LDO]={"L%d%s","ldo%s%d"},
	[BOB]={"B%d%s","bob%s%d"},
	[VS]={"VS%d%s","vs%s%d"},
};

static const struct rpmh_vreg_init_data*rpmh_find_vreg(const struct rpmh_vreg_init_data*table,const char*node_name){
	const struct rpmh_vreg_init_data*entry;
	size_t length=strcspn(node_name,"@");
	for(entry=table;entry->name;entry++)
		if(strlen(entry->name)==length&&strncmp(entry->name,node_name,length)==0)return entry;
	return NULL;
}

static int rpmh_init_vreg(
	rpmh_regulator_data*data,const of_node*node,const char*node_name,
	const char*pmic_id,const struct rpmh_vreg_init_data*table
){
	const struct rpmh_vreg_init_data*entry=rpmh_find_vreg(table,node_name);
	const struct resource_name_formats*format;
	regulator_config config;
	rpmh_vreg*vreg;
	char resource[24];
	uint32_t initial_mode,min,max;
	int r;
	if(data->count>=RPMH_REGULATOR_MAX_RAILS)return E2BIG;
	if(!entry)return EINVAL;
	if(entry->vreg_hw_type>=NUM_REGULATOR_TYPES)return EINVAL;
	format=&vreg_rsc_name_lookup[entry->vreg_hw_type];
	if(strstr(pmic_id,"_E"))r=snprintf(resource,sizeof(resource),format->rsc_name_fmt,entry->index,pmic_id);
	else r=snprintf(resource,sizeof(resource),format->rsc_name_fmt1,pmic_id,entry->index);
	if(r<0||r>=(int)sizeof(resource))return ENAMETOOLONG;
	if(unlikely(!(vreg=zalloc(sizeof(*vreg)))))return ENOMEM;
	vreg->dev=data->dev;
	vreg->hw_data=entry->hw_data;
	vreg->enabled=-1;
	vreg->voltage_selector=-1;
	vreg->always_wait_for_ack=of_count_u8((of_node*)node,"qcom,always-wait-for-ack")>=0;
	if((r=qcom_cmd_db_read_addr(resource,&vreg->address))!=0){
		free(vreg);
		return r;
	}
	vreg->desc=(regulator_desc){
		.name=entry->name,
		.supply_name=entry->supply_name,
		.ops=entry->hw_data->ops,
		.n_voltages=(unsigned)entry->hw_data->n_voltages,
	};
	if(
		entry->hw_data->regulator_type==XOB&&
		!of_read_u32((of_node*)node,"regulator-min-microvolt",&min)&&
		!of_read_u32((of_node*)node,"regulator-max-microvolt",&max)&&min==max
	){
		vreg->desc.fixed_uV=min;
		vreg->desc.n_voltages=1;
	}
	if(!of_read_u32((of_node*)node,"regulator-initial-mode",&initial_mode)){
		unsigned mode;
		if(entry->hw_data->of_map_mode)
			mode=entry->hw_data->of_map_mode(initial_mode);
		else mode=REGULATOR_MODE_INVALID;
		if(!mode||(r=rpmh_regulator_set_mode_bypass(vreg,mode,false))!=0){
			free(vreg);
			if(r)return r;
			return EINVAL;
		}
		vreg->mode=mode;
	}
	memzero(&config,sizeof(config));
	config.dev=data->dev;
	config.of_node=node;
	config.supply_of_node=&data->dev->of;
	config.driver_data=vreg;
	if(!(vreg->rdev=regulator_register(&vreg->desc,&config))){
		r=errno?:EIO;
		free(vreg);
		return r;
	}
	vreg->next=data->regulators;
	data->regulators=vreg;
	data->rdevs[data->count++]=vreg->rdev;
	return 0;
}

static int rpmh_regulator_release(rpmh_regulator_data*data){
	rpmh_vreg*vreg,*next;
	int r;
	if(unlikely(!data))return EINVAL;
	if(data->count&&(r=regulator_bulk_unregister(data->rdevs,data->count))!=0)return r;
	for(vreg=data->regulators;vreg;vreg=next){
		next=vreg->next;
		free(vreg);
	}
	data->regulators=NULL;
	data->count=0;
	memzero(data->rdevs,sizeof(data->rdevs));
	return 0;
}

static int rpmh_regulator_probe(device*dev){
	rpmh_regulator_data*data;
	const struct rpmh_vreg_init_data*table;
	const char*pmic_id;
	fdt tree;
	int node,r;
	if(unlikely(!dev||!(data=dev->data)||!dev->of.match||!(table=dev->of.match->data)))RET(EINVAL);
	if(!(pmic_id=of_read_string(&dev->of,"qcom,pmic-id",NULL))||!*pmic_id||strlen(pmic_id)>8U)RET(EINVAL);
	memzero(data,sizeof(*data));
	data->dev=dev;
	if(unlikely(!(tree=of_node_get_fdt(&dev->of))))RET(ENODEV);
	fdt_for_each_subnode(node,tree,dev->of.node){
		of_node child=dev->of;
		const char*name;
		child.node=node;
		child.match=NULL;
		if(!of_is_enabled(&child))continue;
		if(!(name=fdt_get_name(tree,node,NULL)))return EINVAL;
		if((r=rpmh_init_vreg(data,&child,name,pmic_id,table))!=0){
			int cleanup;
			dev_error(dev,"failed to register %s (%d)",name,r);
			cleanup=rpmh_regulator_release(data);
			if(cleanup)return cleanup;
			return r;
		}
	}
	dev_info(dev,"registered %u Qualcomm RPMh regulators",data->count);
	if(data->count)return 0;
	return ENODEV;
}

static int rpmh_regulator_remove(device*dev){
	rpmh_regulator_data*data=dev?dev->data:NULL;
	if(data)return rpmh_regulator_release(data);
	return EINVAL;
}

static const of_match rpmh_regulator_of_match[]={
	{"qcom,pm8005-rpmh-regulators",pm8005_vreg_data},
	{"qcom,pm8009-rpmh-regulators",pm8009_vreg_data},
	{"qcom,pm8009-1-rpmh-regulators",pm8009_1_vreg_data},
	{"qcom,pm8010-rpmh-regulators",pm8010_vreg_data},
	{"qcom,pm8150-rpmh-regulators",pm8150_vreg_data},
	{"qcom,pm8150l-rpmh-regulators",pm8150l_vreg_data},
	{"qcom,pm8350-rpmh-regulators",pm8350_vreg_data},
	{"qcom,pm8350c-rpmh-regulators",pm8350c_vreg_data},
	{"qcom,pm8450-rpmh-regulators",pm8450_vreg_data},
	{"qcom,pm8550-rpmh-regulators",pm8550_vreg_data},
	{"qcom,pm8550ve-rpmh-regulators",pm8550ve_vreg_data},
	{"qcom,pm8550vs-rpmh-regulators",pm8550vs_vreg_data},
	{"qcom,pm8998-rpmh-regulators",pm8998_vreg_data},
	{"qcom,pmg1110-rpmh-regulators",pmg1110_vreg_data},
	{"qcom,pmi8998-rpmh-regulators",pmi8998_vreg_data},
	{"qcom,pm6150-rpmh-regulators",pm6150_vreg_data},
	{"qcom,pm6150l-rpmh-regulators",pm6150l_vreg_data},
	{"qcom,pm6350-rpmh-regulators",pm6350_vreg_data},
	{"qcom,pmc8180-rpmh-regulators",pm8150_vreg_data},
	{"qcom,pmc8180c-rpmh-regulators",pm8150l_vreg_data},
	{"qcom,pmc8380-rpmh-regulators",pmc8380_vreg_data},
	{"qcom,pmcx0102-rpmh-regulators",pmcx0102_vreg_data},
	{"qcom,pmh0101-rpmh-regulators",pmh0101_vreg_data},
	{"qcom,pmh0104-rpmh-regulators",pmh0104_vreg_data},
	{"qcom,pmh0110-rpmh-regulators",pmh0110_vreg_data},
	{"qcom,pmm8155au-rpmh-regulators",pmm8155au_vreg_data},
	{"qcom,pmm8654au-rpmh-regulators",pmm8654au_vreg_data},
	{"qcom,pmx55-rpmh-regulators",pmx55_vreg_data},
	{"qcom,pmx65-rpmh-regulators",pmx65_vreg_data},
	{"qcom,pmx75-rpmh-regulators",pmx75_vreg_data},
	{"qcom,pm7325-rpmh-regulators",pm7325_vreg_data},
	{"qcom,pm7550-rpmh-regulators",pm7550_vreg_data},
	{"qcom,pmr735a-rpmh-regulators",pmr735a_vreg_data},
	{"qcom,pmr735b-rpmh-regulators",pmr735b_vreg_data},
	{"qcom,pmr735d-rpmh-regulators",pmr735d_vreg_data},
	{"qcom,pm660-rpmh-regulators",pm660_vreg_data},
	{"qcom,pm660l-rpmh-regulators",pm660l_vreg_data},
	{NULL,NULL},
};

static driver rpmh_regulator_driver={
	.id="qcom-rpmh-regulator",
	.name="Qualcomm RPMh regulators",
	.type=DRIVER_REG,
	.data_size=sizeof(rpmh_regulator_data),
	.probe=rpmh_regulator_probe,
	.remove=rpmh_regulator_remove,
	.of=(of_match*)rpmh_regulator_of_match,
};

REGISTER_DRIVER(rpmh_regulator_driver);
