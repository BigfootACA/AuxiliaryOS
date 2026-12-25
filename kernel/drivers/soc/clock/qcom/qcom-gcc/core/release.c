#define TAG "qcom-gcc-release"
#include"qcom-gcc-private.h"

static void qcom_gcc_republish(qcom_gcc_data*data,bool clocks,bool resets,bool domains){
	if(clocks)(void)clk_provider_register(&data->clock_provider);
	if(resets)(void)reset_controller_register(&data->reset);
	if(domains)(void)power_domain_provider_register(&data->domain_provider);
}

static void qcom_gcc_drop_park_votes(qcom_gcc_data*data){
	for(unsigned id=0;data->clocks&&data->profile&&id<data->profile->num_clocks;id++){
		qcom_gcc_clock*clock=&data->clocks[id];
		if(!clock->park_vote.hw)
			continue;
		clk_disable_unprepare(&clock->park_vote);
		clock->park_vote.hw=NULL;
	}
}

static int qcom_gcc_unpublish(qcom_gcc_data*data,bool clocks,bool resets,bool domains){
	bool clocks_removed=false,resets_removed=false,domains_removed=false;
	int r;
	if(domains){
		if((r=power_domain_provider_unregister(&data->domain_provider)))return r;
		domains_removed=true;
	}
	if(resets){
		if((r=reset_controller_unregister(&data->reset)))goto rollback;
		resets_removed=true;
	}
	if(clocks){
		if((r=clk_provider_unregister(&data->clock_provider)))goto rollback;
		clocks_removed=true;
	}
	qcom_gcc_drop_park_votes(data);
	/* A clock firmware consumers still hold is boot protected and cannot unregister: drop the holds first. */
	clk_provider_boot_handoff_abort(&data->clock_provider);
	if (data->registered_count) {
		r = clk_hw_bulk_unregister(data->registered_hws, data->registered_count);
		if (r)
			goto rollback;
	}
	data->registered_count=0;
	return 0;
rollback:
	qcom_gcc_republish(data,clocks_removed,resets_removed,domains_removed);
	return r;
}

static int qcom_gcc_disable_owned_supplies(qcom_gcc_data*data,uint64_t*disabled){
	unsigned id;
	int r;
	if(unlikely(!disabled))return EINVAL;
	*disabled=0;
	if(!data->domains||!data->profile)return 0;
	for(id=0;id<data->profile->num_gdscs;id++){
		qcom_gcc_domain*gdsc=&data->domains[id];
		if(!gdsc->supply_enabled)continue;
		if((r=qcom_gdsc_supply_disable(gdsc)))goto restore;
		*disabled|=UINT64_C(1)<<id;
	}
	return 0;
restore:
	while(id--)if(*disabled&(UINT64_C(1)<<id))
		(void)qcom_gdsc_supply_enable(&data->domains[id]);
	return r;
}

static void qcom_gcc_restore_owned_supplies(qcom_gcc_data*data,uint64_t disabled){
	if(!data->domains||!data->profile)return;
	for(unsigned id=0;id<data->profile->num_gdscs;id++)
		if(disabled&(UINT64_C(1)<<id))
			(void)qcom_gdsc_supply_enable(&data->domains[id]);
}

/*
 * The checks only judge and fill in what they saw. A stop must not allocate, and every formatted log line does, so
 * only a drain turns the result into text; a stop returns the error and leaves the values in data->handoff_fault.
 */
static void qcom_gcc_handoff_report(qcom_gcc_data*data,const qcom_gcc_handoff_fault*fault){
	switch(fault->kind){
	case QCOM_GCC_HANDOFF_GDSC_UNREADABLE:
		dev_err(data->dev,"%s state unreadable at handoff: %s",fault->name,strerror(fault->error));
		break;
	case QCOM_GCC_HANDOFF_GDSC_PWR_ON_CHANGED:
		dev_err(data->dev,"%s PWR_ON changed at handoff: status %#x then %#x",fault->name,fault->first,fault->second);
		break;
	case QCOM_GCC_HANDOFF_GDSC_MIDWAY:
		dev_err(data->dev,"%s is neither on nor off at handoff: GDSCR %#x CFG %#x",fault->name,fault->first,fault->second);
		break;
	case QCOM_GCC_HANDOFF_RCG_UNREADABLE:
		dev_err(data->dev,"%s RCG state unreadable at handoff: %s",fault->name,strerror(fault->error));
		break;
	case QCOM_GCC_HANDOFF_RCG_UPDATE_PENDING:
		dev_err(data->dev,"%s RCG UPDATE pending at handoff: CMD %#x CFG %#x",fault->name,fault->first,fault->second);
		break;
	case QCOM_GCC_HANDOFF_RCG_HW_CONTROL:
		dev_err(data->dev,"%s RCG hardware control set at handoff: CMD %#x CFG %#x",fault->name,fault->first,fault->second);
		break;
	case QCOM_GCC_HANDOFF_NONE:
		/* GDSCR is only logged, so a bring-up can compare it with the status register that decides. */
		if(!fault->own_read)
			break;
		if(fault->own_error)
			dev_dbg(data->dev,"%s GDSCR unreadable at handoff, status %#x",fault->name,fault->first);
		else
			dev_dbg(data->dev,"%s at handoff: GDSCR %#x status %#x",fault->name,fault->own,fault->first);
		break;
	}
}

/* A domain AuxOS switched must be in a state the next owner can finish. */
static int qcom_gcc_handoff_check_gdsc(qcom_gcc_data*data,qcom_gcc_domain*gdsc,bool report,qcom_gcc_handoff_fault*fault){
	const qcom_gcc_gdsc_desc*desc=gdsc->desc;
	uint32_t gdscr=0;
	uint32_t cfg=0;
	uint32_t status;
	bool on;
	bool off;
	int r;
	if(!desc||!gdsc->touched||desc->dummy_on)
		return 0;
	fault->name=desc->name;
	/* A domain without CFG completion bits reports PWR_ON where qcom_gdsc_status() reads it. */
	status=(desc->flags&QCOM_GDSC_POLL_CFG)?desc->gdscr:(desc->hw_ctrl?:desc->gdscr);
	r=qcom_gcc_read(data,desc->bank,status,&gdscr);
	if(r){
		fault->kind=QCOM_GCC_HANDOFF_GDSC_UNREADABLE;
		fault->error=r;
		return r;
	}
	fault->first=gdscr;
	if(!(desc->flags&QCOM_GDSC_POLL_CFG)){
		on=!!(gdscr&QCOM_GDSC_POWER_ON);
		usleep(1);
		r=qcom_gcc_read(data,desc->bank,status,&cfg);
		if(r){
			fault->kind=QCOM_GCC_HANDOFF_GDSC_UNREADABLE;
			fault->error=r;
			return r;
		}
		if(on!=!!(cfg&QCOM_GDSC_POWER_ON)){
			fault->kind=QCOM_GCC_HANDOFF_GDSC_PWR_ON_CHANGED;
			fault->error=ENOTRECOVERABLE;
			fault->second=cfg;
			return ENOTRECOVERABLE;
		}
		if(report&&status!=desc->gdscr){
			fault->own_read=true;
			fault->own_error=qcom_gcc_read(data,desc->bank,desc->gdscr,&fault->own);
		}
		return 0;
	}
	r=qcom_gcc_read(data,desc->bank,desc->gdscr+QCOM_GDSC_CFG_OFFSET,&cfg);
	if(r){
		fault->kind=QCOM_GCC_HANDOFF_GDSC_UNREADABLE;
		fault->error=r;
		return r;
	}
	on=(gdscr&QCOM_GDSC_POWER_ON)&&(cfg&QCOM_GDSC_POWER_UP_COMPLETE);
	off=!!(cfg&QCOM_GDSC_POWER_DOWN_COMPLETE);
	if(on||off)
		return 0;
	fault->kind=QCOM_GCC_HANDOFF_GDSC_MIDWAY;
	fault->error=ENOTRECOVERABLE;
	fault->second=cfg;
	return ENOTRECOVERABLE;
}

/* No RCG may hand over with a command in flight or hardware control enabled. */
static int qcom_gcc_handoff_check_rcg(qcom_gcc_data*data,qcom_gcc_clock*clock,qcom_gcc_handoff_fault*fault){
	const qcom_gcc_clock_desc*desc=clock->desc;
	uint32_t command=0;
	uint32_t cfg=0;
	int r;
	if(!desc||!qcom_is_rcg(desc->type))
		return 0;
	fault->name=desc->name;
	r=qcom_gcc_read(data,desc->bank,desc->reg,&command);
	if(!r)
		r=qcom_gcc_read(data,desc->bank,desc->reg+QCOM_RCG_CFG_REG,&cfg);
	if(r){
		fault->kind=QCOM_GCC_HANDOFF_RCG_UNREADABLE;
		fault->error=r;
		return r;
	}
	fault->first=command;
	fault->second=cfg;
	if(command&QCOM_RCG_CMD_UPDATE){
		fault->kind=QCOM_GCC_HANDOFF_RCG_UPDATE_PENDING;
		fault->error=ENOTRECOVERABLE;
		return ENOTRECOVERABLE;
	}
	if(cfg&QCOM_RCG_CFG_HW_CLK_CTRL){
		fault->kind=QCOM_GCC_HANDOFF_RCG_HW_CONTROL;
		fault->error=ENOTRECOVERABLE;
		return ENOTRECOVERABLE;
	}
	return 0;
}

/* Keep the first fault of this check for whoever has to say why it failed. */
static void qcom_gcc_handoff_note(qcom_gcc_data*data,bool report,int r,const qcom_gcc_handoff_fault*fault,int*result){
	if(report)
		qcom_gcc_handoff_report(data,fault);
	if(!r||*result)
		return;
	*result=r;
	data->handoff_fault=*fault;
}

/* Check every touched domain and every RCG before the next owner takes over. */
static int qcom_gcc_handoff_check(qcom_gcc_data*data,bool report){
	int result=0;
	data->handoff_fault=(qcom_gcc_handoff_fault){0};
	for(unsigned id=0;data->domains&&data->profile&&id<data->profile->num_gdscs;id++){
		qcom_gcc_handoff_fault fault={0};
		int r=qcom_gcc_handoff_check_gdsc(data,&data->domains[id],report,&fault);
		qcom_gcc_handoff_note(data,report,r,&fault,&result);
	}
	for(unsigned id=0;data->clocks&&data->profile&&id<data->profile->num_clocks;id++){
		qcom_gcc_handoff_fault fault={0};
		int r=qcom_gcc_handoff_check_rcg(data,&data->clocks[id],&fault);
		qcom_gcc_handoff_note(data,report,r,&fault,&result);
	}
	return result;
}

static int qcom_gcc_handoff_prepare(device_handoff_participant*participant,void**prepared){
	*prepared=participant->context;
	return 0;
}

/*
 * AuxOS never turns hardware control on, so a root that has it kept it from the system that started AuxOS.
 * Turn it off for the next owner, at the same rate. The update needs a running source: source 0, the crystal or the slow
 * clock, always runs, and so does the source of a root that runs itself, such as one of a lit panel. A running root with
 * settings no update took yet is refused: the update would take them too and change its rate.
 */
static int qcom_gcc_handoff_end_hw_control(qcom_gcc_data*data,qcom_gcc_clock*clock){
	const qcom_gcc_clock_desc*desc=clock->desc;
	uint32_t command;
	uint32_t cfg;
	int r;
	/* The check that follows reports what cannot be read or is refused here. */
	if(!desc||!qcom_is_rcg(desc->type)||
	   qcom_gcc_read(data,desc->bank,desc->reg,&command)||
	   qcom_gcc_read(data,desc->bank,desc->reg+QCOM_RCG_CFG_REG,&cfg))
		return 0;
	if(!(cfg&QCOM_RCG_CFG_HW_CLK_CTRL)||(command&QCOM_RCG_CMD_UPDATE)||
	   ((command&QCOM_RCG_CMD_ROOT_OFF)?(cfg&QCOM_RCG_CFG_SRC_SEL_MASK):(command&QCOM_RCG_CMD_DIRTY_MASK)))
		return 0;
	if(!(r=qcom_gcc_update(data,desc->bank,desc->reg+QCOM_RCG_CFG_REG,QCOM_RCG_CFG_HW_CLK_CTRL,0))&&
	   !(r=qcom_gcc_update(data,desc->bank,desc->reg,QCOM_RCG_CMD_UPDATE,QCOM_RCG_CMD_UPDATE)))
		r=qcom_rcg_wait_update(clock);
	if(r)dev_err(data->dev,"%s hardware control did not end at handoff: %s",desc->name,strerror(r));
	else dev_dbg(data->dev,"%s hardware control ended at handoff: CFG was %#x",desc->name,cfg);
	return r;
}

/* After every other drain: fails the handoff while it can still be undone. */
static int qcom_gcc_handoff_drain(device_handoff_participant*participant,void*prepared){
	qcom_gcc_data*data=prepared;
	int r;
	(void)participant;
	for(unsigned id=0;data->clocks&&data->profile&&id<data->profile->num_clocks;id++)
		if((r=qcom_gcc_handoff_end_hw_control(data,&data->clocks[id])))return r;
	return qcom_gcc_handoff_check(data,true);
}

static void qcom_gcc_handoff_rollback(device_handoff_participant*participant,void*prepared){
	(void)participant;
	(void)prepared;
}

static void qcom_gcc_handoff_release(device_handoff_participant*participant,void*prepared){
	(void)participant;
	(void)prepared;
}

/* After every other stop, so a domain a consumer switched while stopping is seen. Allocation-free: nothing is logged. */
static int qcom_gcc_handoff_stop(device_handoff_participant*participant,void*prepared){
	(void)participant;
	return qcom_gcc_handoff_check(prepared,false);
}

static const device_handoff_ops qcom_gcc_handoff_ops={
	.prepare=qcom_gcc_handoff_prepare,
	.drain=qcom_gcc_handoff_drain,
	.rollback=qcom_gcc_handoff_rollback,
	.release=qcom_gcc_handoff_release,
	.stop=qcom_gcc_handoff_stop,
};

/* A controller with a domain or a root has hardware state to check at handoff. */
static bool qcom_gcc_handoff_needed(const qcom_gcc_profile*profile){
	if(!profile)
		return false;
	if(profile->num_gdscs)
		return true;
	for(unsigned id=0;profile->clocks&&id<profile->num_clocks;id++)
		if(qcom_is_rcg(profile->clocks[id].type))
			return true;
	return false;
}

int qcom_gcc_handoff_register(qcom_gcc_data*data){
	if(!qcom_gcc_handoff_needed(data->profile))
		return 0;
	data->handoff=(device_handoff_participant){
		.name=data->dev->id,
		.ops=&qcom_gcc_handoff_ops,
		.context=data,
		.phase=DEVICE_HANDOFF_CLOCK_POWER,
	};
	return device_handoff_register(&data->handoff);
}

int qcom_gcc_release(qcom_gcc_data*data,bool provider_registered,bool reset_registered,bool domains_registered){
	uint64_t disabled;
	int r;
	if((r=qcom_gcc_disable_owned_supplies(data,&disabled)))return r;
	if(data->handoff.registered&&(r=device_handoff_unregister(&data->handoff))){
		qcom_gcc_restore_owned_supplies(data,disabled);
		return r;
	}
	if((r=qcom_gcc_unpublish(data,provider_registered,reset_registered,domains_registered))){
		qcom_gcc_restore_owned_supplies(data,disabled);
		/* The controller stays published, so its handoff check stays too. */
		if(data->handoff.ops)
			(void)device_handoff_register(&data->handoff);
		return r;
	}
	while(data->num_supplies){
		qcom_gcc_regulator*supply=&data->supplies[data->num_supplies-1U];
		if(supply->enabled){
			if((r=regulator_disable(supply->reg)))return r;
			supply->enabled=false;
		}
		if((r=regulator_put_checked(supply->reg)))return r;
		data->num_supplies--;
	}
	if(data->domains&&data->profile)
		for(unsigned id=0;id<data->profile->num_gdscs;id++)
			if(data->domains[id].supply)regulator_put(data->domains[id].supply);
	if(data->parent_domain)power_domain_put(data->parent_domain);
	if(data->clocks&&data->profile)for(unsigned id=0;id<data->profile->num_clocks;id++){
		qcom_gcc_clock*clock=&data->clocks[id];
		if(clock->parent_handles)for(unsigned index=0;index<clock->desc->parent_count;index++)
			if(clock->parent_handles[index])clk_put(clock->parent_handles[index]);
		free(clock->parent_handles);
		free(clock->parent_hws);
	}
	free(data->binding_domain_slots);
	free(data->domain_slots);
	free(data->domains);
	free(data->registered_hws);
	free(data->hws);
	free(data->clocks);
	free(data->banks);
	free(data->supplies);
	data->binding_domain_slots=NULL;
	if(data->owned_profile){
		qcom_gcc_profile_free(data->owned_profile);
		data->owned_profile=NULL;
		data->profile=NULL;
	}
	data->domain_slots=NULL;
	data->domains=NULL;
	data->registered_hws=NULL;
	data->hws=NULL;
	data->clocks=NULL;
	data->banks=NULL;
	data->parent_domain=NULL;
	data->supplies=NULL;
	data->num_banks=0;
	return 0;
}
