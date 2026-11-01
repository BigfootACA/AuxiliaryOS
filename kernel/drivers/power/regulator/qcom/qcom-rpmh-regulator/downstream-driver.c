/* SPDX-License-Identifier: LGPL-3.0-or-later */

#define TAG "qcom-rpmh-regulator-downstream"
#include"downstream-regulator.h"
#include<kernel/mm/mmio.h>

#define RPMH_DOWNSTREAM_SET_ALL 3U
#define RPMH_DOWNSTREAM_MAX_UV  8191000U

static mutex rpmh_downstream_providers_lock=mutex_initiator("rpmh-arc-sync");
static rpmh_downstream_data*rpmh_downstream_providers;
static bool rpmh_downstream_fail_supply_alloc;

void rpmh_downstream_test_fail_supply_alloc(bool fail){
	__atomic_store_n(&rpmh_downstream_fail_supply_alloc,fail,__ATOMIC_RELAXED);
}

typedef enum rpmh_downstream_hw_type{
	RPMH_DOWNSTREAM_HW_UNKNOWN,
	RPMH_DOWNSTREAM_HW_PMIC4_LDO,
	RPMH_DOWNSTREAM_HW_PMIC4_SMPS,
	RPMH_DOWNSTREAM_HW_PMIC4_BOB,
	RPMH_DOWNSTREAM_HW_PMIC5_LDO,
	RPMH_DOWNSTREAM_HW_PMIC5_HFSMPS,
	RPMH_DOWNSTREAM_HW_PMIC5_FTSMPS,
	RPMH_DOWNSTREAM_HW_PMIC5_BOB,
	RPMH_DOWNSTREAM_HW_PMIC7_LDO,
}rpmh_downstream_hw_type;

static int rpmh_downstream_map_mode(rpmh_downstream_hw_type type,uint32_t generic,rpmh_downstream_mode*mode){
	static const uint8_t hardware[][RPMH_DOWNSTREAM_MAX_MODES]={
		[RPMH_DOWNSTREAM_HW_PMIC4_LDO]={0,4,5,0,7},
		[RPMH_DOWNSTREAM_HW_PMIC4_SMPS]={0,4,5,6,7},
		[RPMH_DOWNSTREAM_HW_PMIC4_BOB]={0,0,1,2,3},
		[RPMH_DOWNSTREAM_HW_PMIC5_LDO]={0,3,4,0,7},
		[RPMH_DOWNSTREAM_HW_PMIC5_HFSMPS]={0,3,4,6,7},
		[RPMH_DOWNSTREAM_HW_PMIC5_FTSMPS]={0,3,0,0,7},
		[RPMH_DOWNSTREAM_HW_PMIC5_BOB]={2,0,4,6,7},
		[RPMH_DOWNSTREAM_HW_PMIC7_LDO]={0,3,4,5,7},
	};
	static const uint8_t framework[][RPMH_DOWNSTREAM_MAX_MODES]={
		[RPMH_DOWNSTREAM_HW_PMIC4_LDO]={0,REGULATOR_MODE_STANDBY,REGULATOR_MODE_IDLE,0,REGULATOR_MODE_FAST},
		[RPMH_DOWNSTREAM_HW_PMIC4_SMPS]={0,REGULATOR_MODE_STANDBY,REGULATOR_MODE_IDLE,REGULATOR_MODE_NORMAL,REGULATOR_MODE_FAST},
		[RPMH_DOWNSTREAM_HW_PMIC4_BOB]={REGULATOR_MODE_STANDBY,0,REGULATOR_MODE_IDLE,REGULATOR_MODE_NORMAL,REGULATOR_MODE_FAST},
		[RPMH_DOWNSTREAM_HW_PMIC5_LDO]={0,REGULATOR_MODE_STANDBY,REGULATOR_MODE_IDLE,0,REGULATOR_MODE_FAST},
		[RPMH_DOWNSTREAM_HW_PMIC5_HFSMPS]={0,REGULATOR_MODE_STANDBY,REGULATOR_MODE_IDLE,REGULATOR_MODE_NORMAL,REGULATOR_MODE_FAST},
		[RPMH_DOWNSTREAM_HW_PMIC5_FTSMPS]={0,REGULATOR_MODE_STANDBY,0,0,REGULATOR_MODE_FAST},
		[RPMH_DOWNSTREAM_HW_PMIC5_BOB]={REGULATOR_MODE_STANDBY,0,REGULATOR_MODE_IDLE,REGULATOR_MODE_NORMAL,REGULATOR_MODE_FAST},
		[RPMH_DOWNSTREAM_HW_PMIC7_LDO]={0,REGULATOR_MODE_STANDBY,REGULATOR_MODE_IDLE,REGULATOR_MODE_NORMAL,REGULATOR_MODE_FAST},
	};
	if(type==RPMH_DOWNSTREAM_HW_UNKNOWN||generic>=RPMH_DOWNSTREAM_MAX_MODES||!framework[type][generic])return EINVAL;
	mode->generic=generic;
	mode->hardware=hardware[type][generic];
	mode->framework=framework[type][generic];
	return 0;
}

static rpmh_downstream_hw_type rpmh_downstream_parse_hw_type(of_node*node){
	char*name=of_read_string(node,"qcom,regulator-type",NULL);
	rpmh_downstream_hw_type type=RPMH_DOWNSTREAM_HW_UNKNOWN;
	if(!name)return type;
	if(strcmp(name,"pmic4-ldo")==0)type=RPMH_DOWNSTREAM_HW_PMIC4_LDO;
	else if(strcmp(name,"pmic4-hfsmps")==0||strcmp(name,"pmic4-ftsmps")==0)type=RPMH_DOWNSTREAM_HW_PMIC4_SMPS;
	else if(strcmp(name,"pmic4-bob")==0)type=RPMH_DOWNSTREAM_HW_PMIC4_BOB;
	else if(strcmp(name,"pmic5-ldo")==0)type=RPMH_DOWNSTREAM_HW_PMIC5_LDO;
	else if(strcmp(name,"pmic5-hfsmps")==0||strcmp(name,"pmic7-hfsmps")==0)type=RPMH_DOWNSTREAM_HW_PMIC5_HFSMPS;
	else if(strcmp(name,"pmic5-ftsmps")==0||strcmp(name,"pmic7-ftsmps")==0)type=RPMH_DOWNSTREAM_HW_PMIC5_FTSMPS;
	else if(strcmp(name,"pmic5-bob")==0||strcmp(name,"pmic7-bob")==0)type=RPMH_DOWNSTREAM_HW_PMIC5_BOB;
	else if(strcmp(name,"pmic7-ldo")==0)type=RPMH_DOWNSTREAM_HW_PMIC7_LDO;
	free(name);
	return type;
}

static int rpmh_downstream_validate_type(rpmh_downstream_data*data){
	if(of_count_u8(&data->dev->of,"qcom,regulator-type")<0)return 0;
	return rpmh_downstream_parse_hw_type(&data->dev->of)==RPMH_DOWNSTREAM_HW_UNKNOWN?EINVAL:0;
}

static int rpmh_downstream_parse_modes(rpmh_downstream_data*data){
	rpmh_downstream_hw_type type=rpmh_downstream_parse_hw_type(&data->dev->of);
	int count=of_count_u32(&data->dev->of,"qcom,supported-modes");
	uint32_t generic,threshold;
	int r;
	if(count<0)return count==-FDT_ERR_NOTFOUND?0:EINVAL;
	if(!count||count>(int)RPMH_DOWNSTREAM_MAX_MODES||of_count_u32(&data->dev->of,"qcom,mode-threshold-currents")!=count)return EINVAL;
	for(int index=0;index<count;index++){
		if(of_read_u32_index(&data->dev->of,"qcom,supported-modes",index,&generic)!=0)return EINVAL;
		if(of_read_u32_index(&data->dev->of,"qcom,mode-threshold-currents",index,&threshold)!=0)return EINVAL;
		if(type==RPMH_DOWNSTREAM_HW_PMIC5_LDO&&!generic){
			if(data->bypass_supported)return EINVAL;
			data->bypass_supported=true;
			continue;
		}
		if(data->mode_count>=RPMH_DOWNSTREAM_MAX_MODES)return E2BIG;
		if((r=rpmh_downstream_map_mode(type,generic,&data->modes[data->mode_count]))!=0)return r;
		if(data->mode_count&&threshold<=data->modes[data->mode_count-1U].min_load_uA)return EINVAL;
		data->modes[data->mode_count++].min_load_uA=threshold;
	}
	if(!data->mode_count&&!data->bypass_supported)return EINVAL;
	return 0;
}

static int rpmh_downstream_parse_levels(rpmh_downstream_data*data){
	const uint8_t*bytes;
	const void*aux;
	size_t length;
	int r;
	if((r=qcom_cmd_db_read_aux_data(data->resource_name,&aux,&length))!=0)return r;
	if(!length||length%2U||length/2U>RPMH_DOWNSTREAM_MAX_LEVELS)return EINVAL;
	bytes=aux;
	for(unsigned index=0;index<length/2U;index++){
		data->levels[index]=(uint32_t)mmio_read8((void*)(bytes+index*2U))|
			((uint32_t)mmio_read8((void*)(bytes+index*2U+1U))<<8);
		if(index&&data->levels[index]==0)break;
		data->levels[index]++;
		data->level_count=index+1U;
	}
	return data->level_count?0:EINVAL;
}

static int rpmh_downstream_supply_name(
	rpmh_downstream_data*data,of_node*node,const char*name,char**supply,of_node**source
){
	char property[128];
	int length,count;
	size_t name_length;
	*supply=NULL;
	*source=node;
	length=snprintf(property,sizeof(property),"%s-parent-supply",name);
	if(length<0||length>=(int)sizeof(property))return 0;
	count=of_count_u32(node,property);
	if(count==-FDT_ERR_NOTFOUND&&node!=&data->dev->of){
		*source=&data->dev->of;
		count=of_count_u32(*source,property);
	}
	if(count<0)return 0;
	if(__atomic_exchange_n(&rpmh_downstream_fail_supply_alloc,false,__ATOMIC_RELAXED))return ENOMEM;
	name_length=strlen(name);
	if(name_length>SIZE_MAX-8U)return EOVERFLOW;
	if(unlikely(!(*supply=zalloc(name_length+8U))))return ENOMEM;
	length=snprintf(*supply,name_length+8U,"%s-parent",name);
	if(length<0||length>=(int)(name_length+8U)){
		free(*supply);
		*supply=NULL;
		return ENAMETOOLONG;
	}
	return 0;
}

static int rpmh_downstream_init_defaults(rpmh_downstream_rail*rail){
	rpmh_downstream_data*data=rail->data;
	rpmh_downstream_hw_type type=rpmh_downstream_parse_hw_type(&data->dev->of);
	rpmh_downstream_mode mode;
	uint32_t value;
	if(!of_read_u32(&rail->node,"qcom,init-enable",&value)){
		rail->enabled=!!value;
		unsigned reg=RPMH_DOWNSTREAM_ENABLE_REG(data->type);
		rail->request[reg]=!!value,rail->valid|=BIT(reg);
	}
	if(data->type==RPMH_DOWNSTREAM_VRM&&!of_read_u32(&rail->node,"qcom,init-voltage",&value)){
		if(value>RPMH_DOWNSTREAM_MAX_UV)return EINVAL;
		rail->selector=(value+999U)/1000U;
		rail->request[0]=rail->selector;
		rail->valid|=BIT(0);
	}else if(data->type==RPMH_DOWNSTREAM_ARC&&!of_read_u32(&rail->node,"qcom,init-voltage-level",&value)){
		for(rail->selector=0;rail->selector<data->level_count;rail->selector++)if(value<=data->levels[rail->selector])break;
		if(rail->selector>=data->level_count)return EINVAL;
		rail->valid|=BIT(0);
	}
	if(data->type==RPMH_DOWNSTREAM_VRM&&!of_read_u32(&rail->node,"qcom,init-mode",&value)){
		if(type==RPMH_DOWNSTREAM_HW_PMIC5_LDO&&!value&&data->bypass_supported){
			rail->mode=REGULATOR_MODE_INVALID;
			rail->bypassed=true;
			rail->request[2]=2U;
			rail->bypass_request=7U;
			rail->bypass_valid=BIT(2);
		}else{
			if(rpmh_downstream_map_mode(type,value,&mode)!=0)return EINVAL;
			rail->mode=mode.framework;
			rail->request[2]=mode.hardware;
		}
		rail->valid|=BIT(2);
	}
	return 0;
}

static int rpmh_downstream_register_rail(rpmh_downstream_data*data,of_node*node){
	rpmh_downstream_rail*rail;
	regulator_config config;
	of_node*supply_node;
	uint32_t min=0,max=0,set;
	int r;
	if(data->count>=RPMH_REGULATOR_MAX_RAILS)return E2BIG;
	rail=&data->rails[data->count];
	memzero(rail,sizeof(*rail));
	rail->data=data;
	rail->node=*node;
	if(!(rail->name=of_read_string(node,"regulator-name",NULL)))return EINVAL;
	if(of_read_u32(node,"qcom,set",&set)!=0||!(set&RPMH_DOWNSTREAM_SET_ALL)){
		r=EINVAL;
		goto fail;
	}
	rail->set=set&RPMH_DOWNSTREAM_SET_ALL;
	if((r=rpmh_downstream_supply_name(data,node,rail->name,
		&rail->supply_name,&supply_node))!=0)goto fail;
	(void)of_read_u32(node,"regulator-min-microvolt",&min);
	(void)of_read_u32(node,"regulator-max-microvolt",&max);
	rail->desc=(regulator_desc){
		.name=rail->name,
		.supply_name=rail->supply_name,
		.ops=data->type==RPMH_DOWNSTREAM_VRM?&rpmh_downstream_vrm_ops:
			(data->type==RPMH_DOWNSTREAM_ARC?&rpmh_downstream_arc_ops:&rpmh_downstream_xob_ops),
		.n_voltages=data->type==RPMH_DOWNSTREAM_VRM?RPMH_DOWNSTREAM_MAX_UV/1000U+1U:
			(data->type==RPMH_DOWNSTREAM_ARC?data->level_count:1U),
		.min_uV=0,
		.uV_step=data->type==RPMH_DOWNSTREAM_VRM?1000U:0U,
		.fixed_uV=data->type==RPMH_DOWNSTREAM_XOB&&min==max?min:0U,
	};
	rail->selector=data->type==RPMH_DOWNSTREAM_VRM?(min+999U)/1000U:0U;
	if((r=rpmh_downstream_init_defaults(rail))!=0)goto fail;
	memzero(&config,sizeof(config));
	config.dev=data->dev;
	config.of_node=node;
	config.supply_of_node=supply_node;
	config.driver_data=rail;
	data->count++;
	if(!(rail->rdev=regulator_register(&rail->desc,&config))){
		data->count--;
		r=errno?:EIO;
		goto fail;
	}
	data->rdevs[data->count-1U]=rail->rdev;
	return 0;
fail:
	free(rail->supply_name);
	free(rail->name);
	memzero(rail,sizeof(*rail));
	return r;
}

static int rpmh_downstream_release(rpmh_downstream_data*data){
	int r;
	mutex_lock_uninterruptible(&rpmh_downstream_providers_lock);
	r=data->count?regulator_bulk_unregister(data->rdevs,data->count):0;
	if(r){
		mutex_unlock(&rpmh_downstream_providers_lock);
		return r;
	}
	for(rpmh_downstream_data**at=&rpmh_downstream_providers;*at;at=&(*at)->next)
		if(*at==data){*at=data->next;break;}
	mutex_unlock(&rpmh_downstream_providers_lock);
	for(unsigned index=0;index<data->count;index++){
		free(data->rails[index].supply_name);
		free(data->rails[index].name);
	}
	free(data->resource_name);
	memzero(data,sizeof(*data));
	return 0;
}

static int rpmh_downstream_probe(device*dev){
	rpmh_downstream_data*data;
	qcom_cmd_db_hw_type hw_type;
	fdt tree;
	int node,r;
	if(unlikely(!dev||!(data=dev->data)||!dev->of.match))return EINVAL;
	memzero(data,sizeof(*data));
	data->dev=dev;
	data->type=(rpmh_downstream_type)(uintptr_t)dev->of.match->data;
	if(!(data->resource_name=of_read_string(&dev->of,"qcom,resource-name",NULL)))return EINVAL;
	/* A shared DT lists rails of PMICs this board does not fit: ENODEV, the command DB holds only fitted ones. */
	if((r=qcom_cmd_db_read_addr(data->resource_name,&data->address))!=0)goto fail;
	if(data->type!=RPMH_DOWNSTREAM_XOB){
		if((r=qcom_cmd_db_read_slave_id(data->resource_name,&hw_type))!=0)goto fail;
		if(
			((data->type==RPMH_DOWNSTREAM_VRM||data->type==RPMH_DOWNSTREAM_PBS)&&hw_type!=QCOM_CMD_DB_HW_VRM)||
			(data->type==RPMH_DOWNSTREAM_ARC&&hw_type!=QCOM_CMD_DB_HW_ARC)
		){
			r=EINVAL;
			goto fail;
		}
	}
	mutex_init(&data->lock,"qcom-rpmh-regulator-downstream");
	data->always_wait_for_ack=of_count_u8(&dev->of,"qcom,always-wait-for-ack")>=0;
	if((r=rpmh_downstream_validate_type(data))!=0)goto fail;
	if(data->type==RPMH_DOWNSTREAM_VRM&&(r=rpmh_downstream_parse_modes(data))!=0)goto fail;
	if(data->type==RPMH_DOWNSTREAM_ARC&&(r=rpmh_downstream_parse_levels(data))!=0)goto fail;
	if(unlikely(!(tree=of_node_get_fdt(&dev->of)))){
		r=ENODEV;
		goto fail;
	}
	fdt_for_each_subnode(node,tree,dev->of.node){
		of_node child=dev->of;
		child.node=node;
		child.match=NULL;
		if(!of_is_enabled(&child)||fdt_getprop(tree,node,"compatible",NULL))continue;
		if((r=rpmh_downstream_register_rail(data,&child))!=0)goto fail;
	}
	if(!data->count){
		r=ENODEV;
		goto fail;
	}
	if(
		of_count_u8(&dev->of,"qcom,send-defaults")>=0&&
		(r=rpmh_downstream_update(&data->rails[0],true))!=0
	)goto fail;
	if(data->type==RPMH_DOWNSTREAM_ARC){
		mutex_lock_uninterruptible(&rpmh_downstream_providers_lock);
		data->next=rpmh_downstream_providers;
		rpmh_downstream_providers=data;
		mutex_unlock(&rpmh_downstream_providers_lock);
		dev_debug(dev,"ARC %s: retain max corner %u during boot requests",
			data->resource_name,data->level_count-1U);
	}
	dev_verb(
		dev,"registered %u downstream RPMh regulator%s for %s",
		data->count,data->count==1?"":"s",data->resource_name
	);
	return 0;
fail:
	if(data->count){
		int cleanup=rpmh_downstream_release(data);
		if(cleanup)return cleanup;
	}else free(data->resource_name),data->resource_name=NULL;
	return r;
}

static void rpmh_downstream_sync_state(void){
	mutex_lock_uninterruptible(&rpmh_downstream_providers_lock);
	for(rpmh_downstream_data*data=rpmh_downstream_providers;data;data=data->next){
		int r;
		if(data->state_synced)continue;
		r=rpmh_downstream_sync(data);
		if(r&&r!=EAGAIN)dev_warn(data->dev,
			"ARC %s: boot handoff failed: %s",data->resource_name,strerror(r));
	}
	mutex_unlock(&rpmh_downstream_providers_lock);
}
REGISTER_PROBE_INIT(rpmh_downstream_sync_state);

static int rpmh_downstream_remove(device*dev){
	rpmh_downstream_data*data=dev?dev->data:NULL;
	return data?rpmh_downstream_release(data):EINVAL;
}

static const of_match rpmh_downstream_matches[]={
	{"qcom,rpmh-vrm-regulator",(void*)(uintptr_t)RPMH_DOWNSTREAM_VRM},
	{"qcom,rpmh-arc-regulator",(void*)(uintptr_t)RPMH_DOWNSTREAM_ARC},
	{"qcom,rpmh-xob-regulator",(void*)(uintptr_t)RPMH_DOWNSTREAM_XOB},
	{"qcom,rpmh-pbs-regulator",(void*)(uintptr_t)RPMH_DOWNSTREAM_PBS},
	{NULL,NULL},
};

driver rpmh_downstream_driver={
	.id="qcom-rpmh-regulator-downstream",
	.name="Qualcomm downstream RPMh regulators",
	.type=DRIVER_REG,
	.data_size=sizeof(rpmh_downstream_data),
	.probe=rpmh_downstream_probe,
	.remove=rpmh_downstream_remove,
	.of=(of_match*)rpmh_downstream_matches,
};

REGISTER_DRIVER(rpmh_downstream_driver);
