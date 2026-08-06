/* SPDX-License-Identifier: LGPL-3.0-or-later */
#include<defines.h>
#include<errno.h>
#include<stddef.h>
#include<stdlib.h>
#include<string.h>
#include<stdio.h>
#include<libfdt.h>
#include<kernel/fdt.h>
#include<kernel/of.h>
#include<kernel/driver.h>
#include<kernel/pwm.h>

static spinlock pwm_lock=spinlock_initiator;
static pwm_chip*pwm_chips;

static pwm_device*pwm_claim(pwm_chip*chip,pwm_device*pwm){
	int r;
	if(unlikely(!chip||!pwm||pwm->chip!=chip||!chip->registered))return NULL;
	spinlock_lock(&pwm_lock);
	if(pwm->requested){
		spinlock_unlock(&pwm_lock);
		return NULL;
	}
	pwm->requested=true;
	spinlock_unlock(&pwm_lock);
	if(chip->ops->request&&(r=chip->ops->request(chip,pwm))!=0){
		spinlock_lock(&pwm_lock);
		pwm->requested=false;
		spinlock_unlock(&pwm_lock);
		return NULL;
	}
	return pwm;
}

int pwmchip_add(pwm_chip*chip){
	pwm_chip*it;
	unsigned i;
	if(unlikely(!chip||!chip->name||!chip->name[0]||!chip->npwm||
		!chip->pwms||!chip->ops||!chip->ops->apply))RET(EINVAL);
	spinlock_lock(&pwm_lock);
	for(it=pwm_chips;it;it=it->next)if(it==chip||
		strcmp(it->name,chip->name)==0){spinlock_unlock(&pwm_lock);RET(EEXIST);}
	spinlock_init(&chip->lock);
	for(i=0;i<chip->npwm;i++){
		chip->pwms[i].chip=chip;
		chip->pwms[i].hwpwm=i;
		chip->pwms[i].index=i;
		chip->pwms[i].state=(pwm_state){0};
		chip->pwms[i].requested=false;
		chip->pwms[i].label=NULL;
	}
	chip->next=pwm_chips,pwm_chips=chip,chip->registered=true;
	spinlock_unlock(&pwm_lock);
	return 0;
}

int pwmchip_remove(pwm_chip*chip){
	pwm_chip**at;
	unsigned i;
	if(unlikely(!chip))RET(EINVAL);
	spinlock_lock(&pwm_lock);
	for(at=&pwm_chips;*at&&*at!=chip;at=&(*at)->next);
	if(!*at){spinlock_unlock(&pwm_lock);RET(ENOENT);}
	for(i=0;i<chip->npwm;i++)if(chip->pwms[i].requested){
		spinlock_unlock(&pwm_lock);RET(EBUSY);
	}
	*at=chip->next,chip->next=NULL,chip->registered=false;
	spinlock_unlock(&pwm_lock);
	return 0;
}

pwm_device*pwm_get(device*consumer,const char*con_id){
	pwm_chip*chip;
	pwm_device*pwm;
	of_phandle_args args;
	device*provider;
	int r;
	unsigned i;
	if(consumer){
		if(con_id&&*con_id){
			r=of_parse_phandle_with_args_by_name(&consumer->of,"pwms",
				"#pwm-cells","pwm-names",con_id,&args);
		}else r=of_parse_phandle_with_args(&consumer->of,"pwms",
			"#pwm-cells",0,&args);
		if(!r){
			provider=device_find_by_node(of_node_get_fdt(&args.node),args.node.node);
			if(!provider||provider->status!=DEVICE_STARTED)return NULL;
			spinlock_lock(&pwm_lock);
			for(chip=pwm_chips;chip;chip=chip->next)
				if(chip->registered&&chip->dev==provider)break;
			spinlock_unlock(&pwm_lock);
			if(!chip)return NULL;
			if(chip->of_xlate)pwm=chip->of_xlate(chip,args.args,
				(unsigned)args.args_count);
			else if(args.args_count>=1&&args.args[0]<chip->npwm)
				pwm=&chip->pwms[args.args[0]];
			else pwm=NULL;
			return pwm_claim(chip,pwm);
		}
	}
	spinlock_lock(&pwm_lock);
	for(chip=pwm_chips;chip;chip=chip->next)for(i=0;i<chip->npwm;i++)
		if(!chip->pwms[i].requested){
			pwm_device*p=&chip->pwms[i];
			spinlock_unlock(&pwm_lock);
			return pwm_claim(chip,p);
		}
	spinlock_unlock(&pwm_lock);
	return NULL;
}

void pwm_put(pwm_device*pwm){pwm_free(pwm);}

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
	pwm->requested=false,pwm->label=NULL;
}

int pwm_apply_state(pwm_device*pwm,const pwm_state*state){
	int r;
	if(unlikely(!pwm||!state||!pwm->chip||!pwm->requested))RET(EINVAL);
	if(unlikely(!state->period_ns||state->duty_cycle_ns>state->period_ns))RET(EINVAL);
	r=pwm->chip->ops->apply(pwm->chip,pwm,state);
	if(!r)pwm->state=*state;
	return r;
}

int pwm_get_state(pwm_device*pwm,pwm_state*state){
	if(unlikely(!pwm||!state||!pwm->chip||!pwm->requested))RET(EINVAL);
	if(pwm->chip->ops->get_state)return pwm->chip->ops->get_state(pwm->chip,pwm,state);
	*state=pwm->state;
	return 0;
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
