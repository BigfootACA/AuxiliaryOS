// SPDX-License-Identifier: LGPL-3.0-or-later
/* Qualcomm SPM/SAW command sequences and low power mode selection. */

#define TAG "qcom-spm"
#include"spm.h"
#include<errno.h>
#include<string.h>
#include<kernel/core/fdt.h>
#include<kernel/core/kernel.h>
#include<kernel/core/of.h>
#include<kernel/mm/mmio.h>

static uint32_t spm_read32(qcom_spm*spm,unsigned offset){
	void*address=spm->base+offset;
	return spm->read32?spm->read32(spm->io_context,address):mmio_read32(address);
}

static void spm_write32(qcom_spm*spm,unsigned offset,uint32_t value){
	void*address=spm->base+offset;
	if(spm->write32)spm->write32(spm->io_context,address,value);
	else mmio_write32(address,value);
}

static int spm_range(qcom_spm*spm,unsigned offset,size_t length){
	if(offset>spm->size||length>spm->size-offset)return ERANGE;
	return 0;
}

static int spm_register_write_sync(
	qcom_spm*spm,enum spm_reg reg,uint32_t value
){
	unsigned offset=spm->data->reg_offset[reg];
	for(unsigned i=0;i<SPM_POLL_RETRIES;i++){
		spm_write32(spm,offset,value);
		if(spm_read32(spm,offset)==value)return 0;
		usleep(1);
	}
	return ETIMEDOUT;
}

static int spm_validate(qcom_spm*spm){
	const qcom_spm_data*data=spm->data;
	if(!spm->base||spm->size<sizeof(uint32_t))return ERANGE;
	for(unsigned i=0;i<SPM_REG_NR;i++){
		unsigned offset=data->reg_offset[i];
		if(offset&&spm_range(spm,offset,sizeof(uint32_t)))return ERANGE;
	}
	if(!data->seq_len)return 0;
	if(data->seq_len>sizeof(data->seq)||!data->seq_len)
		return ERANGE;
	if(!data->reg_offset[SPM_REG_SEQ_ENTRY])return ERANGE;
	if(spm_range(spm,data->reg_offset[SPM_REG_SEQ_ENTRY],
		(data->seq_len+sizeof(uint32_t)-1U)&~(sizeof(uint32_t)-1U)))
		return ERANGE;
	for(unsigned i=0;i<PM_SLEEP_MODE_NR;i++)
		if(data->start_index[i]>=data->seq_len)return ERANGE;
	return 0;
}

static int spm_write_sequence(qcom_spm*spm){
	const qcom_spm_data*data=spm->data;
	unsigned base=data->reg_offset[SPM_REG_SEQ_ENTRY];
	unsigned length=(data->seq_len+sizeof(uint32_t)-1U)&~(sizeof(uint32_t)-1U);
	for(unsigned i=0;i<length;i+=sizeof(uint32_t)){
		uint32_t value=0;
		for(unsigned byte=0;byte<sizeof(uint32_t)&&i+byte<data->seq_len;byte++)
			value|=(uint32_t)data->seq[i+byte]<<(byte*8U);
		spm_write32(spm,base+i,value);
	}
	return 0;
}

static int spm_write_controls(qcom_spm*spm){
	const qcom_spm_data*data=spm->data;
	struct{
		enum spm_reg reg;
		uint32_t value;
	}controls[]={
		{SPM_REG_AVS_CTL,data->avs_ctl},
		{SPM_REG_AVS_LIMIT,data->avs_limit},
		{SPM_REG_CFG,data->spm_cfg},
		{SPM_REG_DLY,data->spm_dly},
		{SPM_REG_PMIC_DLY,data->pmic_dly},
		{SPM_REG_PMIC_DATA_0,data->pmic_data[0]},
		{SPM_REG_PMIC_DATA_1,data->pmic_data[1]},
	};
	for(unsigned i=0;i<ARRAY_SIZE(controls);i++){
		int r;
		if(!data->reg_offset[controls[i].reg])continue;
		if((r=spm_register_write_sync(spm,controls[i].reg,controls[i].value)))
			return r;
	}
	return 0;
}

int qcom_spm_set_mode(qcom_spm*spm,enum pm_sleep_mode mode){
	const qcom_spm_data*data;
	uint32_t value;
	unsigned index;
	if(unlikely(!spm||!(data=spm->data)||mode>=PM_SLEEP_MODE_NR))
		return EINVAL;
	if(!data->reg_offset[SPM_REG_SPM_CTL])return ENOTSUP;
	index=data->start_index[mode];
	if(index>=data->seq_len||index>SPM_CTL_INDEX)return ERANGE;
	value=spm_read32(spm,data->reg_offset[SPM_REG_SPM_CTL]);
	value&=~(SPM_CTL_INDEX<<SPM_CTL_INDEX_SHIFT);
	value|=(index<<SPM_CTL_INDEX_SHIFT)|SPM_CTL_EN;
	return spm_register_write_sync(spm,SPM_REG_SPM_CTL,value);
}

int qcom_spm_set_low_power_mode(device*dev,enum pm_sleep_mode mode){
	qcom_spm*spm=dev?dev->data:NULL;
	return qcom_spm_set_mode(spm,mode);
}

int qcom_spm_probe(device*dev){
	qcom_spm*spm;
	const qcom_spm_data*data;
	fdt tree;
	int r;
	if(unlikely(!dev||!(spm=dev->data)||!dev->of.match||
		!(data=dev->of.match->data)||!dev->res))return EINVAL;
	tree=of_node_get_fdt(&dev->of);
	if(!tree||!fdt_is_enabled(tree,dev->of.node))return ENODEV;
	spm->dev=dev;
	spm->data=data;
	spm->base=(uint8_t*)(uintptr_t)dev->res->base;
	spm->size=dev->res->length;
	if((r=spm_validate(spm))!=0)return r;
	if((r=spm_write_sequence(spm))!=0)return r;
	if((r=spm_write_controls(spm))!=0)return r;
	if(data->reg_offset[SPM_REG_SPM_CTL])
		if((r=qcom_spm_set_mode(spm,PM_SLEEP_MODE_STBY))!=0)return r;
	return 0;
}

int qcom_spm_remove(device*dev){
	qcom_spm*spm=dev?dev->data:NULL;
	if(unlikely(!spm))return EINVAL;
	spm->base=NULL;
	spm->size=0;
	return 0;
}
