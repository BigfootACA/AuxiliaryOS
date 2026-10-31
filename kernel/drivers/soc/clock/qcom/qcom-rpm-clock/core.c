/* SPDX-License-Identifier: LGPL-3.0-or-later */

#define TAG "qcom-rpm-clock"
#include"qcom-rpm-clock.h"

#define RPM_REQUEST_SIZE 12U

static void rpm_put32(uint8_t*p,uint32_t value){
	p[0]=(uint8_t)value;
	p[1]=(uint8_t)(value>>8);
	p[2]=(uint8_t)(value>>16);
	p[3]=(uint8_t)(value>>24);
}

static int rpm_write(qcom_rpm_clock_data*data,int state,
	const qcom_rpm_clock_desc*desc,uint32_t value){
	uint8_t request[RPM_REQUEST_SIZE];
	rpm_put32(request,desc->key);
	rpm_put32(request+4,sizeof(uint32_t));
	rpm_put32(request+8,value);
	return qcom_rpm_smd_write(data->rpm,state,desc->type,desc->id,
		request,sizeof(request));
}

static int rpm_write_rate(qcom_rpm_clock_data*data,int state,
	const qcom_rpm_clock_desc*desc,uint32_t rate_hz){
	uint64_t khz=(rate_hz+999U)/1000U;
	if(khz>UINT32_MAX)return ERANGE;
	return rpm_write(data,state,desc,(uint32_t)khz);
}

static qcom_rpm_clock*rpm_clock(clk_hw*hw){
	return hw?hw->private:NULL;
}

static bool rpm_branch(const qcom_rpm_clock_desc*desc){
	return desc&&(desc->flags&QCOM_RPM_CLOCK_BRANCH);
}

static void rpm_to_active_sleep(const qcom_rpm_clock*clock,uint32_t rate,
	uint32_t*active,uint32_t*sleep){
	*active=rate;
	*sleep=(clock->desc->flags&QCOM_RPM_CLOCK_ACTIVE_ONLY)?0:rate;
}

static int rpm_prepare(clk_hw*hw){
	qcom_rpm_clock*clock=rpm_clock(hw),*peer=clock?clock->peer:NULL;
	qcom_rpm_clock_data*data=clock?clock->owner:NULL;
	uint32_t this_active=0,this_sleep=0,peer_active=0,peer_sleep=0;
	uint32_t active,sleep;
	int r;
	if(unlikely(!clock||!clock->desc||!data))return EINVAL;
	if((r=mutex_lock(&data->lock)))return r;
	if(!clock->rate)goto done;
	rpm_to_active_sleep(clock,clock->rate,&this_active,&this_sleep);
	if(peer&&peer->enabled)
		rpm_to_active_sleep(peer,peer->rate,&peer_active,&peer_sleep);
	active=MAX(this_active,peer_active);
	sleep=MAX(this_sleep,peer_sleep);
	if(rpm_branch(clock->desc)){
		active=!!active;
		sleep=!!sleep;
	}
	r=rpm_write_rate(data,QCOM_SMD_RPM_ACTIVE_STATE,clock->desc,active);
	if(r)goto done;
	r=rpm_write_rate(data,QCOM_SMD_RPM_SLEEP_STATE,clock->desc,sleep);
	if(r)(void)rpm_write_rate(data,QCOM_SMD_RPM_ACTIVE_STATE,clock->desc,peer_active);
	if(!r)clock->enabled=true;
done:
	mutex_unlock(&data->lock);
	return r;
}

static void rpm_unprepare(clk_hw*hw){
	qcom_rpm_clock*clock=rpm_clock(hw),*peer=clock?clock->peer:NULL;
	qcom_rpm_clock_data*data=clock?clock->owner:NULL;
	uint32_t peer_active=0,peer_sleep=0,active,sleep;
	if(unlikely(!clock||!clock->desc||!data))return;
	if(mutex_lock(&data->lock))return;
	if(!clock->rate)goto done;
	if(peer&&peer->enabled)
		rpm_to_active_sleep(peer,peer->rate,&peer_active,&peer_sleep);
	active=rpm_branch(clock->desc)?!!peer_active:peer_active;
	sleep=rpm_branch(clock->desc)?!!peer_sleep:peer_sleep;
	if(rpm_write_rate(data,QCOM_SMD_RPM_ACTIVE_STATE,clock->desc,active))goto done;
	if(rpm_write_rate(data,QCOM_SMD_RPM_SLEEP_STATE,clock->desc,sleep))goto done;
	clock->enabled=false;
done:
	mutex_unlock(&data->lock);
}

static int rpm_set_rate(clk_hw*hw,uint64_t rate,uint64_t parent_rate){
	qcom_rpm_clock*clock=rpm_clock(hw),*peer=clock?clock->peer:NULL;
	qcom_rpm_clock_data*data=clock?clock->owner:NULL;
	uint32_t this_active=0,this_sleep=0,peer_active=0,peer_sleep=0;
	uint32_t active,sleep;
	int r=0;
	(void)parent_rate;
	if(unlikely(!clock||!clock->desc||!data))return EINVAL;
	if(rate>UINT32_MAX)return ERANGE;
	if((r=mutex_lock(&data->lock)))return r;
	if(!clock->enabled)goto done;
	rpm_to_active_sleep(clock,(uint32_t)rate,&this_active,&this_sleep);
	if(peer&&peer->enabled)
		rpm_to_active_sleep(peer,peer->rate,&peer_active,&peer_sleep);
	active=MAX(this_active,peer_active);
	sleep=MAX(this_sleep,peer_sleep);
	if((r=rpm_write_rate(data,QCOM_SMD_RPM_ACTIVE_STATE,clock->desc,active)))goto done;
	if((r=rpm_write_rate(data,QCOM_SMD_RPM_SLEEP_STATE,clock->desc,sleep)))goto done;
	clock->rate=(uint32_t)rate;
done:
	mutex_unlock(&data->lock);
	return r;
}

static uint64_t rpm_recalc_rate(clk_hw*hw,uint64_t parent_rate){
	(void)parent_rate;
	qcom_rpm_clock*clock=rpm_clock(hw);
	return clock?clock->rate:0;
}

static unsigned rpm_get_parent(clk_hw*hw){
	(void)hw;
	return 0;
}

const clk_ops qcom_rpm_clock_ops={
	.prepare=rpm_prepare,
	.unprepare=rpm_unprepare,
	.set_rate=rpm_set_rate,
	.recalc_rate=rpm_recalc_rate,
	.get_parent=rpm_get_parent,
};

static int rpm_handoff(qcom_rpm_clock_data*data,const qcom_rpm_clock_desc*desc){
	uint32_t value=rpm_branch(desc)?1U:INT_MAX;
	int r;
	if((r=rpm_write(data,QCOM_SMD_RPM_ACTIVE_STATE,desc,value)))return r;
	return rpm_write(data,QCOM_SMD_RPM_SLEEP_STATE,desc,value);
}

static int rpm_kickstart_icc(qcom_rpm_clock_data*data){
	int r=0;
	for(unsigned i=0;i<data->profile->num_icc_clocks;i++){
		const qcom_rpm_clock_desc*desc=data->profile->icc_clocks[i];
		if(!desc)continue;
		r=rpm_handoff(data,desc);
		if(r)break;
	}
	return r;
}

static int rpm_enable_scaling(qcom_rpm_clock_data*data){
	static const qcom_rpm_clock_desc scaling={
		.name="rpm-scaling",.type=QCOM_RPM_CLK_MISC,
		.id=QCOM_RPM_SCALING_ENABLE_ID,.key=QCOM_RPM_KEY_ENABLE,
	};
	int r;
	if((r=rpm_write(data,QCOM_SMD_RPM_SLEEP_STATE,&scaling,1)))return r;
	return rpm_write(data,QCOM_SMD_RPM_ACTIVE_STATE,&scaling,1);
}

static int rpm_validate_profile(const qcom_rpm_clock_profile*profile){
	if(!profile||!profile->clocks||!profile->num_clocks)return EINVAL;
	for(unsigned i=0;i<profile->num_clocks;i++){
		const qcom_rpm_clock_desc*desc=&profile->clocks[i];
		if(!desc->name||!desc->type||!desc->key)return EINVAL;
	}
	return 0;
}

static int rpm_register_clocks(qcom_rpm_clock_data*data){
	int r;
	for(unsigned i=0;i<data->num_clocks;i++){
		if(!data->hws[i])continue;
		if((r=clk_hw_register(data->hws[i]))){
			for(unsigned j=0;j<data->registered_count;j++)
				(void)clk_hw_unregister(data->registered[j]);
			data->registered_count=0;
			return r;
		}
		data->registered[data->registered_count++]=data->hws[i];
	}
	return 0;
}

static void rpm_release(qcom_rpm_clock_data*data){
	if(data->provider.registered)(void)clk_provider_unregister(&data->provider);
	for(unsigned i=data->registered_count;i;i--)
		(void)clk_hw_unregister(data->registered[i-1]);
	data->registered_count=0;
	clk_put(data->parent);
	data->parent=NULL;
	if(data->rpm)qcom_smd_rpm_put(data->rpm);
	data->rpm=NULL;
}

int qcom_rpm_clock_probe(device*dev){
	qcom_rpm_clock_data*data;
	const qcom_rpm_clock_profile_group*group;
	const qcom_rpm_clock_profile*profile;
	unsigned max_id=0;
	int r;
	if(unlikely(!dev||!(data=dev->data)||!dev->of.match||!(group=dev->of.match->data)))
		return EINVAL;
	profile=qcom_rpm_clock_find_profile(group,dev->of.match->compatible);
	if(!profile&&group->count==1)profile=group->profiles[0];
	if(!profile)return ENODEV;
	if((r=rpm_validate_profile(profile)))return r;
	memset(data,0,sizeof(*data));
	data->dev=dev;
	data->profile=profile;
	mutex_init(&data->lock,"qcom-rpm-clock");
	for(unsigned i=0;i<profile->num_clocks;i++)
		if(profile->clocks[i].clock_id>max_id)max_id=profile->clocks[i].clock_id;
	data->num_clocks=max_id+1;
	data->clocks=zalloc(sizeof(*data->clocks)*data->num_clocks);
	data->hws=zalloc(sizeof(*data->hws)*data->num_clocks);
	data->registered=zalloc(sizeof(*data->registered)*data->num_clocks);
	if(!data->clocks||!data->hws||!data->registered){r=ENOMEM;goto fail;}
	data->rpm=qcom_smd_rpm_get(dev);
	if(!data->rpm){r=errno==ENODEV?EPROBE_DEFER:errno?:ENODEV;goto fail;}
	errno=0;
	data->parent=clk_get_optional(dev,"xo");
	if(!data->parent&&errno){r=errno;goto fail;}
	if(data->parent)data->parent_hw=data->parent->hw;
	else data->parent_hw=clk_fixed_rate_init(&data->fixed_parent,
		"xo_board",QCOM_RPM_XO_RATE);
	if(!data->parent_hw){r=errno?:EINVAL;goto fail;}
	for(unsigned i=0;i<profile->num_clocks;i++){
		const qcom_rpm_clock_desc*desc=&profile->clocks[i];
		qcom_rpm_clock*clock=&data->clocks[desc->clock_id];
		if(data->hws[desc->clock_id]){r=EINVAL;goto fail;}
		*clock=(qcom_rpm_clock){.owner=data,.desc=desc,.rate=desc->rate};
		clock->hw=(clk_hw){
			.name=desc->name,
			.ops=&qcom_rpm_clock_ops,
			.parents=&data->parent_hw,
			.num_parents=1,
			.private=clock,
		};
		data->hws[desc->clock_id]=&clock->hw;
	}
	for(unsigned i=0;i<profile->num_clocks;i++){
		const qcom_rpm_clock_desc*desc=&profile->clocks[i];
		qcom_rpm_clock*clock=&data->clocks[desc->clock_id];
		for(unsigned j=0;j<profile->num_clocks;j++){
			const qcom_rpm_clock_desc*peer=&profile->clocks[j];
			if(peer->type==desc->type&&
			   peer->clock_id==(desc->clock_id^1U)&&
			   peer->clock_id!=desc->clock_id&&peer->id==desc->id){
				clock->peer=&data->clocks[peer->clock_id];
				break;
			}
		}
	}
	for(unsigned i=0;i<profile->num_clocks;i++){
		const qcom_rpm_clock_desc*desc=&profile->clocks[i];
		if((r=rpm_handoff(data,desc)))goto fail;
	}
	if((r=rpm_kickstart_icc(data)))goto fail;
	if((r=rpm_enable_scaling(data)))goto fail;
	if((r=rpm_register_clocks(data)))goto fail;
	data->provider=(clk_provider){
		.dev=dev,
		.clocks=data->hws,
		.num_clocks=data->num_clocks,
		.clock_cells=1,
		.xlate=clk_provider_simple_xlate,
	};
	if((r=clk_provider_register(&data->provider)))goto fail;
	dev_info(dev,"Qualcomm RPM clock provider registered (%u clocks)",data->num_clocks);
	return 0;
fail:
	rpm_release(data);
	return r;
}

int qcom_rpm_clock_remove(device*dev){
	qcom_rpm_clock_data*data=dev?dev->data:NULL;
	if(!data||!data->profile)return EINVAL;
	rpm_release(data);
	memset(data,0,sizeof(*data));
	return 0;
}

const qcom_rpm_clock_profile*qcom_rpm_clock_find_profile(
	const qcom_rpm_clock_profile_group*group,const char*compatible){
	if(!group||!compatible)return NULL;
	for(unsigned i=0;i<group->count;i++)
		if(group->profiles[i]&&group->profiles[i]->compatible&&
		   !strcmp(group->profiles[i]->compatible,compatible))
			return group->profiles[i];
	return NULL;
}
