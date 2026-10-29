/* SPDX-License-Identifier: LGPL-3.0-or-later */
#include<defines.h>
#include<errno.h>
#include<stddef.h>
#include<stdlib.h>
#include<string.h>
#include<stdio.h>
#include<libfdt.h>
#include<kernel/core/fdt.h>
#include<kernel/core/of.h>
#include<kernel/core/driver.h>
#include<kernel/connections/pwm.h>

static spinlock pwm_lock=spinlock_initiator;
static pwm_chip*pwm_chips;

static pwm_device*pwm_claim(pwm_chip*chip,pwm_device*pwm){
	int r;
	if(unlikely(!chip||!pwm||pwm->chip!=chip||!chip->registered))
		return PSETERR(ENODEV);
	spinlock_lock(&pwm_lock);
	if(pwm->requested){
		spinlock_unlock(&pwm_lock);
		return PSETERR(EBUSY);
	}
	pwm->requested=true;
	spinlock_unlock(&pwm_lock);
	if(chip->ops->request&&(r=chip->ops->request(chip,pwm))!=0){
		spinlock_lock(&pwm_lock);
		pwm->requested=false;
		spinlock_unlock(&pwm_lock);
		return PSETERR(r);
	}
	return pwm;
}

int pwmchip_add(pwm_chip*chip){
	pwm_chip*it;
	unsigned i;
	if(unlikely(!chip||!chip->name||!chip->name[0]||!chip->npwm||!chip->pwms||!chip->ops||!chip->ops->apply))RET(EINVAL);
	spinlock_lock(&pwm_lock);
	for(it=pwm_chips;it;it=it->next)if(it==chip||strcmp(it->name,chip->name)==0){
		spinlock_unlock(&pwm_lock);
		RET(EEXIST);
	}
	spinlock_init(&chip->lock);
	for(i=0;i<chip->npwm;i++){
		chip->pwms[i].chip=chip;
		chip->pwms[i].hwpwm=i;
		chip->pwms[i].index=i;
		chip->pwms[i].state=(pwm_state){0};
		chip->pwms[i].args=(pwm_state){0};
		chip->pwms[i].requested=false;
		chip->pwms[i].args_valid=false;
		chip->pwms[i].label=NULL;
	}
	chip->next=pwm_chips;
	pwm_chips=chip;
	chip->registered=true;
	spinlock_unlock(&pwm_lock);
	return 0;
}

int pwmchip_remove(pwm_chip*chip){
	pwm_chip**at;
	unsigned i;
	if(unlikely(!chip))RET(EINVAL);
	spinlock_lock(&pwm_lock);
	for(at=&pwm_chips;*at&&*at!=chip;at=&(*at)->next);
	if(!*at){
		spinlock_unlock(&pwm_lock);
		RET(ENOENT);
	}
	for(i=0;i<chip->npwm;i++)if(chip->pwms[i].requested){
		spinlock_unlock(&pwm_lock);
		RET(EBUSY);
	}
	*at=chip->next;
	chip->next=NULL;
	chip->registered=false;
	spinlock_unlock(&pwm_lock);
	return 0;
}

static pwm_device*pwm_of_xlate_standard(
	pwm_chip*chip,const uint32_t*args,unsigned count
){
	pwm_device*pwm;
	if(unlikely(!chip||!args||count<1||args[0]>=chip->npwm))
		return PSETERR(EINVAL);
	pwm=&chip->pwms[args[0]];
	pwm->args=(pwm_state){0};
	if(count>1){
		if(!args[1])return PSETERR(EINVAL);
		pwm->args.period_ns=args[1];
		pwm->args_valid=true;
	}
	pwm->args.polarity_inversed=count>2&&
		(args[2]&PWM_POLARITY_INVERTED);
	return pwm;
}

pwm_device*pwm_get_from_node(device*consumer,of_node*node,const char*con_id){
	pwm_chip*chip;
	pwm_device*pwm;
	of_phandle_args args;
	device*provider;
	bool have_chip=false;
	int r;
	unsigned i;
	if(consumer){
		if(!node)return PSETERR(EINVAL);
		if(con_id&&*con_id){
			r=of_parse_phandle_with_args_by_name(
				node,"pwms","#pwm-cells","pwm-names",con_id,&args
			);
		}else r=of_parse_phandle_with_args(
			node,"pwms","#pwm-cells",0,&args
		);
		if(r)return PSETERR(r);
		provider=device_find_owner_by_node(of_node_get_fdt(&args.node),args.node.node);
		if(!provider||provider->status!=DEVICE_STARTED)
			return PSETERR(EPROBE_DEFER);
		spinlock_lock(&pwm_lock);
		for(chip=pwm_chips;chip;chip=chip->next)
			if(chip->registered&&chip->dev==provider)break;
		spinlock_unlock(&pwm_lock);
		if(!chip)return PSETERR(EPROBE_DEFER);
		if(chip->of_xlate)pwm=chip->of_xlate(
			chip,args.args,(unsigned)args.args_count
		);
		else pwm=pwm_of_xlate_standard(
			chip,args.args,(unsigned)args.args_count
		);
		if(!pwm)return NULL;
		pwm=pwm_claim(chip,pwm);
		if(pwm)pwm->label=con_id&&*con_id?con_id:consumer->id;
		return pwm;
	}
	spinlock_lock(&pwm_lock);
	for(chip=pwm_chips;chip;chip=chip->next){
		if(!chip->registered)continue;
		have_chip=true;
		for(i=0;i<chip->npwm;i++)if(!chip->pwms[i].requested){
			pwm_device*p=&chip->pwms[i];
			spinlock_unlock(&pwm_lock);
			return pwm_claim(chip,p);
		}
	}
	spinlock_unlock(&pwm_lock);
	return PSETERR(have_chip?EBUSY:ENODEV);
}

pwm_device*pwm_get(device*consumer,const char*con_id){
	return pwm_get_from_node(consumer,consumer?&consumer->of:NULL,con_id);
}

void pwm_put(pwm_device*pwm){
	pwm_free(pwm);
}

int pwm_request(pwm_device*pwm,const char*label){
	if(unlikely(!pwm||!pwm->chip||!pwm->chip->registered))RET(ENODEV);
	if(!pwm_claim(pwm->chip,pwm))RET(EBUSY);
	pwm->label=label;
	return 0;
}

void pwm_free(pwm_device*pwm){
	if(!pwm||!pwm->chip||!pwm->requested)return;
	if(pwm->state.enabled)pwm_disable(pwm);
	if(pwm->chip->ops->free)pwm->chip->ops->free(pwm->chip,pwm);
	spinlock_lock(&pwm_lock);
	pwm->requested=false;
	pwm->label=NULL;
	spinlock_unlock(&pwm_lock);
}

int pwm_apply_state(pwm_device*pwm,const pwm_state*state){
	int r;
	if(unlikely(!pwm||!state||!pwm->chip||!pwm->requested))RET(EINVAL);
	if(unlikely(!state->period_ns||state->duty_cycle_ns>state->period_ns))RET(EINVAL);
	r=pwm->chip->ops->apply(pwm->chip,pwm,state);
	if(!r)pwm->state=*state;
	return r;
}

int pwm_apply_pattern(pwm_device*pwm,const pwm_state*state,
	const pwm_pattern_entry*pattern,unsigned count,unsigned flags
){
	int r;
	if(!pwm||!pwm->chip||!pwm->requested||!state||!pattern||count<2)return EINVAL;
	if(!state->period_ns||!state->enabled||state->polarity_inversed)return EINVAL;
	if(flags&~PWM_PATTERN_FLAGS_MASK)return EINVAL;
	for(unsigned i=0;i<count;i++){
		if(!pattern[i].duration_ms)return ERANGE;
		if(!(flags&PWM_PATTERN_RAW)&&
			pattern[i].duty_cycle_ns>state->period_ns)return ERANGE;
	}
	if(!pwm->chip->ops->apply_pattern)return ENOTSUP;
	r=pwm->chip->ops->apply_pattern(pwm->chip,pwm,state,pattern,count,flags);
	if(!r)pwm->state=*state;
	return r;
}

int pwm_get_state(pwm_device*pwm,pwm_state*state){
	int r;
	if(unlikely(!pwm||!state||!pwm->chip||!pwm->requested))RET(EINVAL);
	if(pwm->chip->ops->get_state){
		r=pwm->chip->ops->get_state(pwm->chip,pwm,state);
		if(!r)pwm->state=*state;
		return r;
	}
	*state=pwm->state;
	return 0;
}

int pwm_init_state(pwm_device*pwm,pwm_state*state){
	int r;
	if(unlikely(!pwm||!state))RET(EINVAL);
	if((r=pwm_get_state(pwm,state))!=0)*state=pwm->state;
	if(pwm->args_valid){
		state->period_ns=pwm->args.period_ns;
		state->polarity_inversed=pwm->args.polarity_inversed;
	}
	state->duty_cycle_ns=0;
	return state->period_ns?0:(r?:EINVAL);
}

int pwm_enable(pwm_device*pwm){
	pwm_state state;
	if(unlikely(pwm_get_state(pwm,&state)!=0))RET(EINVAL);
	state.enabled=true;
	return pwm_apply_state(pwm,&state);
}

void pwm_disable(pwm_device*pwm){
	pwm_state state;
	if(!pwm||pwm_get_state(pwm,&state)!=0)return;
	state.enabled=false;
	(void)pwm_apply_state(pwm,&state);
}
