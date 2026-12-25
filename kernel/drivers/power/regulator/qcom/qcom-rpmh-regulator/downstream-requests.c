/* SPDX-License-Identifier: LGPL-3.0-or-later */

#define TAG "qcom-rpmh-regulator-downstream"
#include"downstream-regulator.h"

#define RPMH_DOWNSTREAM_SET_ACTIVE 1U
#define RPMH_DOWNSTREAM_SET_SLEEP  2U

static int rpmh_downstream_send(
	rpmh_downstream_data*data,qcom_rpmh_state state,
	const uint32_t values[RPMH_DOWNSTREAM_REG_COUNT],uint32_t valid,bool wait
){
	qcom_rpmh_command commands[RPMH_DOWNSTREAM_REG_COUNT];
	unsigned count=0;
	for(unsigned reg=0;reg<RPMH_DOWNSTREAM_REG_COUNT;reg++)if(valid&BIT(reg))commands[count++]=(qcom_rpmh_command){
		.address=data->address+reg*sizeof(uint32_t),
		.data=values[reg],
		.wait=wait||data->always_wait_for_ack,
	};
	if(!count)return 0;
	return qcom_rpmh_write(data->dev,state,commands,count);
}

static void rpmh_downstream_aggregate(
	rpmh_downstream_data*data,unsigned set,uint32_t values[RPMH_DOWNSTREAM_REG_COUNT],uint32_t*valid
){
	memzero(values,RPMH_DOWNSTREAM_REG_COUNT*sizeof(*values));
	*valid=0;
	for(unsigned index=0;index<data->count;index++){
		rpmh_downstream_rail*rail=&data->rails[index];
		if(!(rail->set&set))continue;
		if(data->type==RPMH_DOWNSTREAM_ARC){
			if(rail->selector>=data->level_count||!(rail->valid&BIT(0)))continue;
			/* An unspecified enable is not an OFF request. */
			if(data->levels[0]==1U&&!(rail->valid&BIT(1)))continue;
			unsigned corner=rail->enabled||data->levels[0]!=1U?rail->selector:0U;
			values[0]=MAX(values[0],corner);
			*valid|=BIT(0);
			continue;
		}
		for(unsigned reg=0;reg<RPMH_DOWNSTREAM_REG_COUNT;reg++)if(rail->valid&BIT(reg)){
			values[reg]=MAX(values[reg],rail->request[reg]);
			*valid|=BIT(reg);
		}
	}
	if(data->type==RPMH_DOWNSTREAM_ARC&&data->level_count){
		if(!data->state_synced){
			values[0]=data->level_count-1U;
			*valid|=BIT(0);
		}else if(data->boot_vote_sent)*valid|=BIT(0);
	}
}

static int rpmh_downstream_update_locked(rpmh_downstream_data*data,bool wait){
	uint32_t active[RPMH_DOWNSTREAM_REG_COUNT],sleep[RPMH_DOWNSTREAM_REG_COUNT];
	uint32_t active_valid,sleep_valid;
	bool sleep_differs;
	int r=0;
	rpmh_downstream_aggregate(data,RPMH_DOWNSTREAM_SET_SLEEP,sleep,&sleep_valid);
	rpmh_downstream_aggregate(data,RPMH_DOWNSTREAM_SET_ACTIVE,active,&active_valid);
	/* As downstream Linux: a sleep set equal to the active set needs no sleep/wake TCS slots. */
	sleep_differs=data->sleep_request_sent;
	for(unsigned reg=0;!sleep_differs&&reg<RPMH_DOWNSTREAM_REG_COUNT;reg++)
		if((sleep_valid&BIT(reg))&&sleep[reg]!=active[reg])sleep_differs=true;
	if(sleep_differs){
		r=rpmh_downstream_send(data,QCOM_RPMH_SLEEP_STATE,sleep,sleep_valid,false);
		if(!r)r=rpmh_downstream_send(data,QCOM_RPMH_WAKE_ONLY_STATE,active,active_valid,false);
		if(!r)data->sleep_request_sent=true;
	}
	if(!r)r=rpmh_downstream_send(data,QCOM_RPMH_ACTIVE_ONLY_STATE,active,active_valid,wait);
	if(!r&&data->type==RPMH_DOWNSTREAM_ARC&&!data->state_synced)data->boot_vote_sent=true;
	return r;
}

int rpmh_downstream_update(rpmh_downstream_rail*rail,bool wait){
	rpmh_downstream_data*data;
	int r;
	if(!rail||!rail->data)return EINVAL;
	data=rail->data;
	mutex_lock_uninterruptible(&data->lock);
	r=rpmh_downstream_update_locked(data,wait);
	mutex_unlock(&data->lock);
	return r;
}

int rpmh_downstream_sync(rpmh_downstream_data*data){
	bool enable_known=false;
	int r;
	if(!data||data->type!=RPMH_DOWNSTREAM_ARC)return EINVAL;
	mutex_lock_uninterruptible(&data->lock);
	for(unsigned i=0;i<data->count;i++)
		if(data->rails[i].valid&BIT(1))enable_known=true;
	if(data->levels[0]==1U&&!enable_known){
		mutex_unlock(&data->lock);
		return EAGAIN;
	}
	data->state_synced=true;
	r=rpmh_downstream_update_locked(data,true);
	if(r)data->state_synced=false;
	mutex_unlock(&data->lock);
	return r;
}

static int rpmh_downstream_list_arc(regulator_dev*rdev,unsigned selector){
	rpmh_downstream_rail*rail=regulator_get_drvdata(rdev);
	if(unlikely(!rail||!rail->data||selector>=rail->data->level_count))return -EINVAL;
	return rail->data->levels[selector]>INT_MAX?-ERANGE:(int)rail->data->levels[selector];
}

static int rpmh_downstream_get_selector(regulator_dev*rdev){
	rpmh_downstream_rail*rail=regulator_get_drvdata(rdev);
	return rail?(int)rail->selector:-EINVAL;
}

static int rpmh_downstream_set_selector(regulator_dev*rdev,unsigned selector){
	rpmh_downstream_rail*rail=regulator_get_drvdata(rdev);
	uint32_t previous_request,previous_valid;
	unsigned previous;
	int r;
	if(unlikely(!rail||selector>=rail->desc.n_voltages))return EINVAL;
	mutex_lock_uninterruptible(&rail->data->lock);
	previous=rail->selector;
	previous_request=rail->request[0];
	previous_valid=rail->valid;
	rail->selector=selector;
	if(rail->data->type==RPMH_DOWNSTREAM_VRM||rail->data->type==RPMH_DOWNSTREAM_ARC){
		rail->request[0]=selector;
		rail->valid|=BIT(0);
	}
	r=rpmh_downstream_update_locked(rail->data,selector>previous);
	if(r){
		rail->selector=previous;
		rail->request[0]=previous_request;
		rail->valid=previous_valid;
	}
	mutex_unlock(&rail->data->lock);
	return r;
}

static int rpmh_downstream_set_enabled(regulator_dev*rdev,bool enabled){
	rpmh_downstream_rail*rail=regulator_get_drvdata(rdev);
	uint32_t previous_request,previous_valid;
	unsigned reg;
	bool previous;
	int r;
	if(unlikely(!rail||!rail->data))return EINVAL;
	if(rail->data->type==RPMH_DOWNSTREAM_ARC&&rail->data->levels[0]!=1U)return enabled?0:ENOTSUP;
	mutex_lock_uninterruptible(&rail->data->lock);
	previous=rail->enabled;
	reg=RPMH_DOWNSTREAM_ENABLE_REG(rail->data->type);
	previous_request=rail->request[reg];
	previous_valid=rail->valid;
	rail->enabled=enabled;
	rail->valid|=BIT(reg);
	if(rail->data->type!=RPMH_DOWNSTREAM_ARC){
		rail->request[reg]=enabled?1U:0U;
		rail->valid|=BIT(reg);
	}
	r=rpmh_downstream_update_locked(rail->data,enabled);
	if(r){
		rail->enabled=previous;
		rail->request[reg]=previous_request;
		rail->valid=previous_valid;
	}
	mutex_unlock(&rail->data->lock);
	return r;
}

static int rpmh_downstream_enable(regulator_dev*rdev){
	return rpmh_downstream_set_enabled(rdev,true);
}

static int rpmh_downstream_disable(regulator_dev*rdev){
	return rpmh_downstream_set_enabled(rdev,false);
}

static int rpmh_downstream_is_enabled(regulator_dev*rdev){
	rpmh_downstream_rail*rail=regulator_get_drvdata(rdev);
	return rail?(rail->enabled?1:0):-EINVAL;
}

static int rpmh_downstream_set_mode(regulator_dev*rdev,unsigned mode){
	rpmh_downstream_rail*rail=regulator_get_drvdata(rdev);
	uint32_t previous_request,previous_valid;
	uint32_t previous_bypass_request,previous_bypass_valid;
	unsigned previous;
	int r;
	if(unlikely(!rail||!rail->data))return EINVAL;
	for(unsigned index=0;index<rail->data->mode_count;index++)if(rail->data->modes[index].framework==mode){
		mutex_lock_uninterruptible(&rail->data->lock);
		previous=rail->mode;
		previous_request=rail->request[2];
		previous_valid=rail->valid;
		previous_bypass_request=rail->bypass_request;
		previous_bypass_valid=rail->bypass_valid;
		rail->mode=mode;
		if(rail->bypassed){
			rail->bypass_request=rail->data->modes[index].hardware;
			rail->bypass_valid|=BIT(2);
		}else{
			rail->request[2]=rail->data->modes[index].hardware;
			rail->valid|=BIT(2);
		}
		r=rpmh_downstream_update_locked(rail->data,true);
		if(r){
			rail->mode=previous;
			rail->request[2]=previous_request;
			rail->valid=previous_valid;
			rail->bypass_request=previous_bypass_request;
			rail->bypass_valid=previous_bypass_valid;
		}
		mutex_unlock(&rail->data->lock);
		return r;
	}
	return EINVAL;
}

static int rpmh_downstream_set_bypass(regulator_dev*rdev,bool enable){
	rpmh_downstream_rail*rail=regulator_get_drvdata(rdev);
	uint32_t previous_request,previous_valid;
	uint32_t previous_bypass_request,previous_bypass_valid;
	bool previous_bypassed;
	int r;
	if(unlikely(!rail||!rail->data||!rail->data->bypass_supported))return EINVAL;
	mutex_lock_uninterruptible(&rail->data->lock);
	if(enable==rail->bypassed){
		mutex_unlock(&rail->data->lock);
		return 0;
	}
	previous_request=rail->request[2];
	previous_valid=rail->valid;
	previous_bypass_request=rail->bypass_request;
	previous_bypass_valid=rail->bypass_valid;
	previous_bypassed=rail->bypassed;
	if(enable){
		if(rail->valid&BIT(2)){
			rail->bypass_request=rail->request[2];
			rail->bypass_valid=BIT(2);
		}else{
			rail->bypass_request=7U;
			rail->bypass_valid=BIT(2);
		}
		rail->request[2]=2U;
		rail->valid|=BIT(2);
	}else{
		rail->request[2]=rail->bypass_request;
		rail->valid=(rail->valid&~BIT(2))|rail->bypass_valid;
	}
	rail->bypassed=enable;
	r=rpmh_downstream_update_locked(rail->data,true);
	if(r){
		rail->request[2]=previous_request;
		rail->valid=previous_valid;
		rail->bypass_request=previous_bypass_request;
		rail->bypass_valid=previous_bypass_valid;
		rail->bypassed=previous_bypassed;
	}
	mutex_unlock(&rail->data->lock);
	return r;
}

static int rpmh_downstream_get_bypass(regulator_dev*rdev,bool*enabled){
	rpmh_downstream_rail*rail=regulator_get_drvdata(rdev);
	if(unlikely(!rail||!rail->data||!rail->data->bypass_supported||!enabled))return EINVAL;
	*enabled=rail->bypassed;
	return 0;
}

static unsigned rpmh_downstream_get_mode(regulator_dev*rdev){
	rpmh_downstream_rail*rail=regulator_get_drvdata(rdev);
	return rail?rail->mode:REGULATOR_MODE_INVALID;
}

static unsigned rpmh_downstream_get_optimum_mode(regulator_dev*rdev,int input_uV,int output_uV,int load_uA){
	rpmh_downstream_rail*rail=regulator_get_drvdata(rdev);
	unsigned mode=REGULATOR_MODE_INVALID;
	(void)input_uV,(void)output_uV;
	if(!rail||!rail->data||load_uA<0)return mode;
	for(unsigned index=0;index<rail->data->mode_count;index++)
		if((uint32_t)load_uA>=rail->data->modes[index].min_load_uA)mode=rail->data->modes[index].framework;
	return mode;
}

const regulator_ops rpmh_downstream_vrm_ops={
	.enable=rpmh_downstream_enable,
	.disable=rpmh_downstream_disable,
	.is_enabled=rpmh_downstream_is_enabled,
	.get_voltage_sel=rpmh_downstream_get_selector,
	.set_voltage_sel=rpmh_downstream_set_selector,
	.set_mode=rpmh_downstream_set_mode,
	.get_mode=rpmh_downstream_get_mode,
	.get_optimum_mode=rpmh_downstream_get_optimum_mode,
	.set_bypass=rpmh_downstream_set_bypass,
	.get_bypass=rpmh_downstream_get_bypass,
};

const regulator_ops rpmh_downstream_arc_ops={
	.enable=rpmh_downstream_enable,
	.disable=rpmh_downstream_disable,
	.is_enabled=rpmh_downstream_is_enabled,
	.list_voltage=rpmh_downstream_list_arc,
	.get_voltage_sel=rpmh_downstream_get_selector,
	.set_voltage_sel=rpmh_downstream_set_selector,
};

const regulator_ops rpmh_downstream_xob_ops={
	.enable=rpmh_downstream_enable,
	.disable=rpmh_downstream_disable,
	.is_enabled=rpmh_downstream_is_enabled,
};
