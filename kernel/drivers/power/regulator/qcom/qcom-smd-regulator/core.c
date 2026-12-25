/*
 * Copyright (C) 2026 BigfootACA <bigfoot@classfun.cn>
 * SPDX-License-Identifier: LGPL-3.0-or-later
 *
 * Qualcomm RPM-SMD regulator requests and registration, adapted from Linux
 * drivers/regulator/qcom_smd-regulator.c.
 */

#define TAG "qcom-smd-regulator"
#include<defines.h>
#include<errno.h>
#include<limits.h>
#include<stddef.h>
#include<stdint.h>
#include<stdbool.h>
#include<stdlib.h>
#include<string.h>
#include<kernel/core/log.h>
#include<kernel/core/of.h>
#include<kernel/core/driver.h>
#include<libfdt.h>
#include<kernel/power/regulator.h>
#include<kernel/soc/qcom/smd-rpm.h>
#include"../../../../soc/qcom/smd-rpm/smd-rpm.h"
#include"smd-regulator.h"

typedef struct smd_regulator_request{
	uint32_t key;
	uint32_t nbytes;
	uint32_t value;
}smd_regulator_request;

static void smd_regulator_put32(uint8_t*data,uint32_t value){
#if __BYTE_ORDER__==__ORDER_BIG_ENDIAN__
	value=__builtin_bswap32(value);
#endif
	memcpy(data,&value,sizeof(value));
}

static int smd_regulator_lookup_voltage(
	const struct smd_regulator_hw*hw,unsigned selector
){
	uint64_t uV;
	if(unlikely(!hw||selector>=hw->n_voltages))return -EINVAL;
	for(size_t i=0;i<hw->num_ranges;i++){
		const struct smd_regulator_range*range=&hw->ranges[i];
		if(selector<range->min_sel||selector>range->max_sel)continue;
		uV=(uint64_t)range->min_uV+
			(uint64_t)(selector-range->min_sel)*range->step_uV;
		return uV>INT_MAX?-ERANGE:(int)uV;
	}
	return -EINVAL;
}

static int smd_regulator_write_active(struct qcom_smd_regulator*vreg){
	smd_regulator_request req[SMD_REG_MAX_REQUESTS];
	size_t count=0;
	int r;

	if(vreg->enabled_updated){
		req[count].key=SMD_REG_KEY_SWEN;
		req[count].nbytes=sizeof(uint32_t);
		req[count++].value=vreg->enabled;
	}
	if(vreg->uv_updated&&vreg->enabled){
		req[count].key=SMD_REG_KEY_UV;
		req[count].nbytes=sizeof(uint32_t);
		req[count++].value=(uint32_t)vreg->uV;
	}
	if(vreg->load_updated&&vreg->enabled){
		req[count].key=SMD_REG_KEY_MA;
		req[count].nbytes=sizeof(uint32_t);
		req[count++].value=vreg->load/1000U;
	}
	if(!count)return 0;
	for(size_t i=0;i<count;i++){
		smd_regulator_put32((uint8_t*)&req[i].key,req[i].key);
		smd_regulator_put32((uint8_t*)&req[i].nbytes,req[i].nbytes);
		smd_regulator_put32((uint8_t*)&req[i].value,req[i].value);
	}
	r=qcom_rpm_smd_write(vreg->rpm,QCOM_SMD_RPM_ACTIVE_STATE,
		vreg->hw->resource_type,vreg->hw->resource_id,req,
		sizeof(*req)*count);
	if(!r){
		vreg->enabled_updated=false;
		if(vreg->enabled){
			vreg->uv_updated=false;
			vreg->load_updated=false;
		}
	}
	return r;
}

static int smd_regulator_enable(regulator_dev*rdev){
	struct qcom_smd_regulator*vreg=regulator_get_drvdata(rdev);
	bool old_enabled;
	int r;
	if(unlikely(!vreg))return EINVAL;
	old_enabled=vreg->enabled;
	vreg->enabled=true;
	vreg->enabled_updated=true;
	if((r=smd_regulator_write_active(vreg)))vreg->enabled=old_enabled;
	return r;
}

static int smd_regulator_disable(regulator_dev*rdev){
	struct qcom_smd_regulator*vreg=regulator_get_drvdata(rdev);
	bool old_enabled;
	int r;
	if(unlikely(!vreg))return EINVAL;
	old_enabled=vreg->enabled;
	vreg->enabled=false;
	vreg->enabled_updated=true;
	if((r=smd_regulator_write_active(vreg)))vreg->enabled=old_enabled;
	return r;
}

static int smd_regulator_is_enabled(regulator_dev*rdev){
	struct qcom_smd_regulator*vreg=regulator_get_drvdata(rdev);
	return vreg?vreg->enabled:-EINVAL;
}

static int smd_regulator_list_voltage(regulator_dev*rdev,unsigned selector){
	struct qcom_smd_regulator*vreg=regulator_get_drvdata(rdev);
	return vreg?smd_regulator_lookup_voltage(vreg->hw,selector):-EINVAL;
}

static int smd_regulator_get_voltage_sel(regulator_dev*rdev){
	struct qcom_smd_regulator*vreg=regulator_get_drvdata(rdev);
	if(unlikely(!vreg))return -EINVAL;
	return vreg->selector>=0?vreg->selector:-ENOTSUP;
}

static int smd_regulator_set_voltage_sel(regulator_dev*rdev,unsigned selector){
	struct qcom_smd_regulator*vreg=regulator_get_drvdata(rdev);
	int old_selector,old_uV,uV,r;
	if(unlikely(!vreg))return EINVAL;
	if((uV=smd_regulator_lookup_voltage(vreg->hw,selector))<0)return -uV;
	old_selector=vreg->selector;
	old_uV=vreg->uV;
	vreg->selector=(int)selector;
	vreg->uV=uV;
	vreg->uv_updated=true;
	if((r=smd_regulator_write_active(vreg))){
		vreg->selector=old_selector;
		vreg->uV=old_uV;
	}
	return r;
}

static int smd_regulator_set_load(regulator_dev*rdev,int load_uA){
	struct qcom_smd_regulator*vreg=regulator_get_drvdata(rdev);
	uint32_t old_load;
	int r;
	if(unlikely(!vreg)||load_uA<0)return EINVAL;
	old_load=vreg->load;
	vreg->load=(uint32_t)load_uA;
	vreg->load_updated=true;
	if((r=smd_regulator_write_active(vreg)))vreg->load=old_load;
	return r;
}

const regulator_ops smd_regulator_voltage_ops={
	.enable=smd_regulator_enable,
	.disable=smd_regulator_disable,
	.is_enabled=smd_regulator_is_enabled,
	.list_voltage=smd_regulator_list_voltage,
	.get_voltage_sel=smd_regulator_get_voltage_sel,
	.set_voltage_sel=smd_regulator_set_voltage_sel,
	.set_load=smd_regulator_set_load,
};

const regulator_ops smd_regulator_bob_ops={
	.enable=smd_regulator_enable,
	.disable=smd_regulator_disable,
	.is_enabled=smd_regulator_is_enabled,
	.list_voltage=smd_regulator_list_voltage,
	.get_voltage_sel=smd_regulator_get_voltage_sel,
	.set_voltage_sel=smd_regulator_set_voltage_sel,
};

const regulator_ops smd_regulator_switch_ops={
	.enable=smd_regulator_enable,
	.disable=smd_regulator_disable,
	.is_enabled=smd_regulator_is_enabled,
};

static const struct smd_regulator_hw*smd_regulator_find(
	const struct smd_regulator_table*table,const char*node_name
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

static bool smd_regulator_hw_valid(const struct smd_regulator_hw*hw){
	if(!hw||!hw->name||!*hw->name)return false;
	if(hw->kind==SMD_REG_KIND_SWITCH)
		return !hw->ranges&&!hw->num_ranges&&!hw->n_voltages;
	if(hw->kind!=SMD_REG_KIND_VOLTAGE&&hw->kind!=SMD_REG_KIND_BOB)
		return false;
	if(!hw->ranges||!hw->num_ranges||!hw->n_voltages)return false;
	for(size_t i=0;i<hw->num_ranges;i++){
		const struct smd_regulator_range*range=&hw->ranges[i];
		if(range->min_sel>range->max_sel||range->max_sel>=hw->n_voltages)
			return false;
		if(i&&range->min_sel<=hw->ranges[i-1].max_sel)return false;
	}
	return true;
}

static void smd_regulator_destroy(struct qcom_smd_regulator*vreg){
	if(unlikely(!vreg))return;
	free(vreg);
}

/*
 * Refuse to publish a second provider for the same RPM parameter: an
 * independent voter would overwrite this rail without coordination.
 */
static int smd_regulator_claim(struct qcom_smd_regulator*vreg){
	uint32_t keys[3];
	size_t count=0;
	int r;

	keys[count++]=SMD_REG_KEY_SWEN;
	if(vreg->hw->kind!=SMD_REG_KIND_SWITCH)keys[count++]=SMD_REG_KEY_UV;
	if(vreg->hw->kind==SMD_REG_KIND_VOLTAGE)keys[count++]=SMD_REG_KEY_MA;
	for(size_t i=0;i<count;i++){
		r=qcom_smd_rpm_claim_key(vreg->rpm,
			vreg->hw->resource_type,vreg->hw->resource_id,keys[i],vreg);
		if(r){
			qcom_smd_rpm_release_owner(vreg->rpm,vreg);
			return r;
		}
	}
	return 0;
}

static int smd_regulator_rollback(smd_regulator_data*data){
	while(data->count){
		struct qcom_smd_regulator*vreg=data->rails[data->count-1];
		if(vreg&&vreg->rdev){
			int r=regulator_unregister(vreg->rdev);
			if(r)return r;
			vreg->rdev=NULL;
		}
		if(data->rpm&&vreg)qcom_smd_rpm_release_owner(data->rpm,vreg);
		data->rails[--data->count]=NULL;
		smd_regulator_destroy(vreg);
	}
	return 0;
}

int qcom_smd_regulator_core_probe(device*dev){
	smd_regulator_data*data;
	const struct smd_regulator_table*table;
	struct qcom_smd_rpm*rpm;
	fdt tree;
	int node;
	int r=0,cleanup;

	if(unlikely(!dev||!dev->data||!dev->of.match))RET(EINVAL);
	table=dev->of.match->data;
	if(unlikely(!table||!table->rails||!table->num_rails||
	   table->num_rails>SMD_REG_MAX_RAILS))RET(EINVAL);
	data=dev->data;
	memzero(data,sizeof(*data));
	data->table=table;
	rpm=qcom_smd_rpm_get(dev);
	if(!rpm)return errno==ENODEV?EPROBE_DEFER:errno?:ENODEV;
	data->rpm=rpm;
	if(!(tree=of_node_get_fdt(&dev->of))){
		r=ENODEV;
		goto fail;
	}
	fdt_for_each_subnode(node,tree,dev->of.node){
		of_node child=dev->of;
		const struct smd_regulator_hw*hw;
		struct qcom_smd_regulator*vreg;
		const char*name;
		regulator_config config;

		child.node=node;
		child.match=NULL;
		if(!of_is_enabled(&child))continue;
		if(!(name=fdt_get_name(tree,node,NULL))){
			r=EINVAL;
			goto fail;
		}
		if(!(hw=smd_regulator_find(table,name))){
			log_error("unknown RPM-SMD regulator %s",name);
			r=EINVAL;
			goto fail;
		}
		if(!smd_regulator_hw_valid(hw)){
			log_error("invalid RPM-SMD regulator data for %s",name);
			r=EINVAL;
			goto fail;
		}
		if(data->count>=SMD_REG_MAX_RAILS){
			r=E2BIG;
			goto fail;
		}
		if(!(vreg=zalloc(sizeof(*vreg)))){
			r=ENOMEM;
			goto fail;
		}
		vreg->dev=dev;
		vreg->rpm=rpm;
		vreg->hw=hw;
		vreg->desc.supply_name=hw->supply;
		vreg->desc.name=hw->name;
		switch(hw->kind){
			case SMD_REG_KIND_SWITCH:
				vreg->desc.ops=&smd_regulator_switch_ops;
				vreg->selector=-1;
				break;
			case SMD_REG_KIND_BOB:
				vreg->desc.ops=&smd_regulator_bob_ops;
				vreg->desc.n_voltages=hw->n_voltages;
				vreg->selector=0;
				vreg->uV=smd_regulator_lookup_voltage(hw,0);
				if(vreg->uV<0){
					r=-vreg->uV;
					smd_regulator_destroy(vreg);
					goto fail;
				}
				break;
			default:
				vreg->desc.ops=&smd_regulator_voltage_ops;
				vreg->desc.n_voltages=hw->n_voltages;
				/*
				 * The framework asks for the current selector
				 * before every write. Publish the first
				 * selector as the cached state until a request
				 * replaces it; nothing is sent until the rail
				 * is enabled.
				 */
				vreg->selector=0;
				vreg->uV=smd_regulator_lookup_voltage(hw,0);
				if(vreg->uV<0){
					r=-vreg->uV;
					smd_regulator_destroy(vreg);
					goto fail;
				}
				break;
		}
		memzero(&config,sizeof(config));
		config.dev=dev;
		config.of_node=&child;
		config.supply_of_node=&dev->of;
		config.driver_data=vreg;
		if((r=smd_regulator_claim(vreg))){
			smd_regulator_destroy(vreg);
			goto fail;
		}
		if(!(vreg->rdev=regulator_register(&vreg->desc,&config))){
			r=errno?:EIO;
			qcom_smd_rpm_release_owner(rpm,vreg);
			smd_regulator_destroy(vreg);
			goto fail;
		}
		data->rails[data->count++]=vreg;
	}
	if(!data->count){
		r=ENODEV;
		goto fail;
	}
	dev_info(dev,"registered %zu Qualcomm RPM-SMD regulators",data->count);
	return 0;
fail:
	cleanup=smd_regulator_rollback(data);
	if(cleanup){
		dev->remove_pending=true;
		return cleanup;
	}
	qcom_smd_rpm_put(data->rpm);
	data->rpm=NULL;
	return r;
}

int qcom_smd_regulator_core_remove(device*dev){
	smd_regulator_data*data=dev?dev->data:NULL;
	int r;
	if(unlikely(!data))return EINVAL;
	while(data->count){
		struct qcom_smd_regulator*vreg=data->rails[data->count-1];
		if(vreg&&vreg->rdev){
			if((r=regulator_unregister(vreg->rdev)))return r;
			vreg->rdev=NULL;
		}
		if(vreg)qcom_smd_rpm_release_owner(data->rpm,vreg);
		data->rails[--data->count]=NULL;
		smd_regulator_destroy(vreg);
	}
	qcom_smd_rpm_put(data->rpm);
	data->rpm=NULL;
	data->table=NULL;
	return 0;
}
