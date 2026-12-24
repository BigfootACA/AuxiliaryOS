/* SPDX-License-Identifier: LGPL-3.0-or-later */
/* Qualcomm RPM-SMD clocks, adapted from Linux clk-smd-rpm.c. */

#define TAG "qcom-smd-rpm-clk"
#include<defines.h>
#include<assert.h>
#include<errno.h>
#include<limits.h>
#include<stdint.h>
#include<stddef.h>
#include<stdbool.h>
#include<stdlib.h>
#include<string.h>
#include<kernel/core/kernel.h>
#include<kernel/core/log.h>
#include<kernel/core/sections.h>
#include<kernel/core/initdata.h>
#include<kernel/core/driver.h>
#include<kernel/soc/clock.h>
#include<kernel/soc/qcom/smd-rpm.h>
#include<kernel/task/sync.h>
#include"../../../qcom/smd-rpm/smd-rpm.h"
#include"profile-msm8916.h"

typedef struct qcom_rpm_clock qcom_rpm_clock;
typedef struct qcom_rpm_clock_data qcom_rpm_clock_data;

struct qcom_rpm_clock{
	clk_hw hw;
	qcom_rpm_clock_data*data;
	const qcom_rpm_clock_desc*desc;
	qcom_rpm_clock*peer;
	unsigned index;
	uint64_t rate;
	bool enabled;
};

struct qcom_rpm_clock_data{
	device*dev;
	struct qcom_smd_rpm*rpm;
	qcom_rpm_clock*clocks;
	clk_hw**hws;
	unsigned count;
	unsigned max_id;
	clk_provider provider;
	mutex lock;
};

static uint32_t qcom_rpm_clock_le32(uint32_t value){
#if __BYTE_ORDER__==__ORDER_BIG_ENDIAN__
	return __builtin_bswap32(value);
#else
	return value;
#endif
}

static qcom_rpm_clock*qcom_rpm_clock_from_hw(clk_hw*hw){
	return hw?hw->private:NULL;
}

static int qcom_rpm_clock_write(qcom_rpm_clock_data*data,int state,
	uint32_t resource_type,uint32_t resource_id,uint32_t key,uint32_t value){
	struct __attribute__((packed)){
		uint32_t key;
		uint32_t nbytes;
		uint32_t value;
	}req;
	if(unlikely(!data||!data->rpm))return EINVAL;
	req.key=qcom_rpm_clock_le32(key);
	req.nbytes=qcom_rpm_clock_le32(sizeof(uint32_t));
	req.value=qcom_rpm_clock_le32(value);
	return qcom_rpm_smd_write(data->rpm,state,resource_type,resource_id,
		&req,sizeof(req));
}

static int qcom_rpm_clock_send(qcom_rpm_clock*clock,int state,uint32_t value){
	if(unlikely(!clock||!clock->desc))return EINVAL;
	return qcom_rpm_clock_write(clock->data,state,clock->desc->resource_type,
		clock->desc->resource_id,clock->desc->key,value);
}

/*
 * Hand the clock to the RPM at its maximum rate, or enable branches, so
 * the firmware does not gate a source that the bootloader left running.
 */
static int qcom_rpm_clock_handoff(qcom_rpm_clock*clock){
	uint32_t value;
	int r;
	if(unlikely(!clock||!clock->desc))return EINVAL;
	/* Respect the profile's firmware handoff list. */
	if(clock->desc->no_handoff)return 0;
	value=clock->desc->branch?1U:(uint32_t)INT_MAX;
	if((r=qcom_rpm_clock_send(clock,QCOM_SMD_RPM_ACTIVE_STATE,value))!=0)
		return r;
	return qcom_rpm_clock_send(clock,QCOM_SMD_RPM_SLEEP_STATE,value);
}

#define QCOM_RPM_CLOCK_SCALING_ENABLE_ID 2U

static int qcom_rpm_clock_enable_scaling(qcom_rpm_clock_data*data){
	int r;
	if(unlikely(!data||!data->rpm))return EINVAL;
	if((r=qcom_smd_rpm_claim_key(data->rpm,RPM_CLK_RES_MISC,
		QCOM_RPM_CLOCK_SCALING_ENABLE_ID,RPM_CLK_KEY_ENABLE,data))!=0)
		return r;
	if((r=qcom_rpm_clock_write(data,QCOM_SMD_RPM_SLEEP_STATE,
		RPM_CLK_RES_MISC,QCOM_RPM_CLOCK_SCALING_ENABLE_ID,
		RPM_CLK_KEY_ENABLE,1))!=0)return r;
	return qcom_rpm_clock_write(data,QCOM_SMD_RPM_ACTIVE_STATE,
		RPM_CLK_RES_MISC,QCOM_RPM_CLOCK_SCALING_ENABLE_ID,
		RPM_CLK_KEY_ENABLE,1);
}

static void qcom_rpm_clock_active_sleep(
	qcom_rpm_clock*clock,uint64_t rate,uint64_t*active,uint64_t*sleep
){
	*active=rate;
	*sleep=clock->desc->active_only?0:rate;
}

static int qcom_rpm_clock_apply(qcom_rpm_clock*clock,uint64_t rate){
	qcom_rpm_clock*peer=NULL;
	uint64_t active,sleep,peer_active=0,peer_sleep=0;
	uint32_t restore;
	int r;
	peer=clock->peer;
	qcom_rpm_clock_active_sleep(clock,rate,&active,&sleep);
	if(peer&&peer->enabled)
		qcom_rpm_clock_active_sleep(peer,peer->rate,&peer_active,&peer_sleep);
	active=active>peer_active?active:peer_active;
	sleep=sleep>peer_sleep?sleep:peer_sleep;
	if(clock->desc->branch){
		active=!!active;
		sleep=!!sleep;
	}
	/* The RPM interface takes rates in kHz; branch votes become 0 or 1. */
	if(active>UINT32_MAX-999U||sleep>UINT32_MAX-999U)return ERANGE;
	active=qcom_rpm_clock_khz(active);
	sleep=qcom_rpm_clock_khz(sleep);
	restore=clock->desc->branch?!!peer_active:qcom_rpm_clock_khz(peer_active);
	if((r=qcom_rpm_clock_send(clock,QCOM_SMD_RPM_ACTIVE_STATE,(uint32_t)active))!=0)
		return r;
	r=qcom_rpm_clock_send(clock,QCOM_SMD_RPM_SLEEP_STATE,(uint32_t)sleep);
	if(r)(void)qcom_rpm_clock_send(clock,QCOM_SMD_RPM_ACTIVE_STATE,restore);
	return r;
}

static int qcom_rpm_clock_prepare(clk_hw*hw){
	qcom_rpm_clock*clock=qcom_rpm_clock_from_hw(hw);
	int r;
	if(unlikely(!clock))return EINVAL;
	mutex_lock_uninterruptible(&clock->data->lock);
	if(!clock->rate||clock->enabled){
		clock->enabled=true;
		mutex_unlock(&clock->data->lock);
		return 0;
	}
	r=qcom_rpm_clock_apply(clock,clock->rate);
	if(!r)clock->enabled=true;
	mutex_unlock(&clock->data->lock);
	return r;
}

static void qcom_rpm_clock_unprepare(clk_hw*hw){
	qcom_rpm_clock*clock=qcom_rpm_clock_from_hw(hw);
	int r;
	if(unlikely(!clock))return;
	if(clock->desc->critical)return;
	mutex_lock_uninterruptible(&clock->data->lock);
	if(!clock->enabled){
		mutex_unlock(&clock->data->lock);
		return;
	}
	clock->enabled=false;
	if((r=qcom_rpm_clock_apply(clock,0))!=0)
		dev_warn(clock->data->dev,"%s disable failed: %s",clock->desc->name,strerror(r));
	mutex_unlock(&clock->data->lock);
}

static uint64_t qcom_rpm_clock_recalc_rate(clk_hw*hw,uint64_t parent_rate){
	qcom_rpm_clock*clock=qcom_rpm_clock_from_hw(hw);
	(void)parent_rate;
	return clock?clock->rate:0;
}

static int qcom_rpm_clock_set_rate(clk_hw*hw,uint64_t rate,uint64_t parent_rate){
	qcom_rpm_clock*clock=qcom_rpm_clock_from_hw(hw);
	int r=0;
	(void)parent_rate;
	if(unlikely(!clock||rate>UINT32_MAX))return EINVAL;
	mutex_lock_uninterruptible(&clock->data->lock);
	if(clock->enabled&&(r=qcom_rpm_clock_apply(clock,rate))!=0){
		mutex_unlock(&clock->data->lock);
		return r;
	}
	clock->rate=rate;
	mutex_unlock(&clock->data->lock);
	return 0;
}

static int qcom_rpm_clock_is_enabled(clk_hw*hw){
	qcom_rpm_clock*clock=qcom_rpm_clock_from_hw(hw);
	return clock?clock->enabled:0;
}

static const clk_ops qcom_rpm_clock_ops={
	.prepare=qcom_rpm_clock_prepare,
	.unprepare=qcom_rpm_clock_unprepare,
	.is_enabled=qcom_rpm_clock_is_enabled,
	.recalc_rate=qcom_rpm_clock_recalc_rate,
	.set_rate=qcom_rpm_clock_set_rate,
};

static const clk_ops qcom_rpm_clock_branch_ops={
	.prepare=qcom_rpm_clock_prepare,
	.unprepare=qcom_rpm_clock_unprepare,
	.is_enabled=qcom_rpm_clock_is_enabled,
	.recalc_rate=qcom_rpm_clock_recalc_rate,
};

static int qcom_rpm_clock_claim(qcom_rpm_clock*clock){
	const qcom_rpm_clock_desc*desc=clock->desc;
	if(clock->peer&&clock->peer->index>clock->index)return 0;
	return qcom_smd_rpm_claim_key(clock->data->rpm,desc->resource_type,
		desc->resource_id,desc->key,clock->data);
}

static int qcom_rpm_clock_release(qcom_rpm_clock_data*data){
	unsigned i;
	if(unlikely(!data))return EINVAL;
	if(data->provider.registered){
		(void)clk_provider_unregister(&data->provider);
		data->provider.registered=false;
	}
	for(i=0;i<=data->max_id;i++)
		if(data->hws&&data->hws[i])(void)clk_hw_unregister(data->hws[i]);
	if(data->rpm)qcom_smd_rpm_release_owner(data->rpm,data);
	free(data->hws);
	data->hws=NULL;
	free(data->clocks);
	data->clocks=NULL;
	if(data->rpm){
		qcom_smd_rpm_put(data->rpm);
		data->rpm=NULL;
	}
	return 0;
}

static int qcom_rpm_clock_probe(device*dev){
	qcom_rpm_clock_data*data;
	const qcom_rpm_clock_profile*profile;
	unsigned i;
	int r;
	if(unlikely(!dev||!(data=dev->data)||!dev->of.match||
	   !(profile=dev->of.match->data)||!profile->clocks||!profile->count))return EINVAL;
	memzero(data,sizeof(*data));
	data->dev=dev;
	mutex_init(&data->lock,"qcom-rpm-clk");
	if(!(data->rpm=qcom_smd_rpm_get(dev)))
		return errno==ENODEV?EPROBE_DEFER:errno?:EPROBE_DEFER;
	data->count=profile->count;
	data->clocks=zalloc(sizeof(*data->clocks)*data->count);
	if(!data->clocks){
		r=ENOMEM;
		goto fail;
	}
	for(i=0;i<data->count;i++){
		qcom_rpm_clock*clock=&data->clocks[i];
		if(profile->clocks[i].clock_id>data->max_id)
			data->max_id=profile->clocks[i].clock_id;
		clock->data=data;
		clock->index=i;
		clock->desc=&profile->clocks[i];
		clock->rate=clock->desc->rate;
		clock->enabled=clock->desc->critical;
		clock->hw=(clk_hw){
			.name=clock->desc->name,
			.ops=clock->desc->branch?
				&qcom_rpm_clock_branch_ops:&qcom_rpm_clock_ops,
			.flags=clock->desc->critical?CLK_IS_CRITICAL:0,
			.private=clock,
		};
	}
	for(i=0;i<data->count;i++){
		qcom_rpm_clock*clock=&data->clocks[i];
		if(clock->desc->peer<0)continue;
		for(unsigned j=0;j<data->count;j++)
			if(data->clocks[j].desc->clock_id==(uint16_t)clock->desc->peer){
				clock->peer=&data->clocks[j];
				break;
			}
		if(!clock->peer){
			r=EINVAL;
			goto fail;
		}
	}
	data->hws=zalloc(sizeof(*data->hws)*(data->max_id+1));
	if(!data->hws){
		r=ENOMEM;
		goto fail;
	}
	for(i=0;i<data->count;i++){
		qcom_rpm_clock*clock=&data->clocks[i];
		if((r=qcom_rpm_clock_claim(clock))!=0)goto fail;
		if((r=qcom_rpm_clock_handoff(clock))!=0)goto fail;
	}
	if((r=qcom_rpm_clock_enable_scaling(data))!=0)goto fail;
	for(i=0;i<data->count;i++){
		qcom_rpm_clock*clock=&data->clocks[i];
		if((r=clk_hw_register(&clock->hw))!=0)goto fail;
		data->hws[clock->desc->clock_id]=&clock->hw;
	}
	data->provider=(clk_provider){
		.dev=dev,
		.clocks=data->hws,
		.num_clocks=data->max_id+1,
		.clock_cells=1,
	};
	if((r=clk_provider_register(&data->provider))!=0)goto fail;
	dev_info(dev,"registered %u RPM clocks",data->count);
	return 0;
fail:
	(void)qcom_rpm_clock_release(data);
	return r;
}

static int qcom_rpm_clock_remove(device*dev){
	qcom_rpm_clock_data*data=dev?dev->data:NULL;
	if(unlikely(!data))return EINVAL;
	return qcom_rpm_clock_release(data);
}

static of_match qcom_rpm_clock_of_match[]={
	{"qcom,rpmcc-msm8916",&qcom_rpm_msm8916_profile},
	{NULL,NULL},
};

static driver qcom_smd_rpm_clock_driver={
	.id="qcom-smd-rpm-clock",
	.name="Qualcomm RPM-SMD Clock",
	.type=DRIVER_CLOCK,
	.data_size=sizeof(qcom_rpm_clock_data),
	.probe=qcom_rpm_clock_probe,
	.remove=qcom_rpm_clock_remove,
	.of=qcom_rpm_clock_of_match,
};

REGISTER_DRIVER(qcom_smd_rpm_clock_driver);
