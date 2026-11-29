/* SPDX-License-Identifier: LGPL-3.0-or-later */

#include<defines.h>
#include<errno.h>
#include<stdint.h>
#include<stdlib.h>
#include<string.h>
#include<kernel/interaction/input/input.h>

static int input_ff_check_effect(const input_dev*dev,const input_ff_effect*effect){
	if(!dev||!effect||!dev->ff)return ENODEV;
	if(effect->type<FF_EFFECT_MIN||effect->type>FF_EFFECT_MAX||
		!input_test_capability((input_dev*)dev,EV_FF,effect->type))return EINVAL;
	if(effect->type==FF_PERIODIC&&(
		effect->u.periodic.waveform<FF_WAVEFORM_MIN||
		effect->u.periodic.waveform>FF_WAVEFORM_MAX||
		!input_test_capability((input_dev*)dev,EV_FF,effect->u.periodic.waveform)))return EINVAL;
	return 0;
}

static bool input_ff_effects_compatible(
	const input_ff_effect*effect,const input_ff_effect*old
){
	return effect->type==old->type&&
		(effect->type!=FF_PERIODIC||effect->u.periodic.waveform==old->u.periodic.waveform);
}

static bool input_ff_supports(const input_ff_device*ff,unsigned code){
	return ff&&code<=FF_MAX&&!!(ff->ffbit[code/64U]&BIT(code%64U));
}

static int input_ff_compatible_effect(input_ff_device*ff,input_ff_effect*effect){
	unsigned magnitude;
	if(input_ff_supports(ff,effect->type))return 0;
	if(effect->type!=FF_RUMBLE||!input_ff_supports(ff,FF_PERIODIC))return EINVAL;
	magnitude=effect->u.rumble.strong_magnitude/3U+effect->u.rumble.weak_magnitude/6U;
	effect->type=FF_PERIODIC;
	memzero(&effect->u.periodic,sizeof(effect->u.periodic));
	effect->u.periodic.waveform=FF_SINE;
	effect->u.periodic.period=50;
	effect->u.periodic.magnitude=(int16_t)magnitude;
	return 0;
}

int input_ff_create(input_dev*dev,unsigned max_effects){
	input_ff_device*ff;
	if(!dev||!max_effects||max_effects>FF_MAX_EFFECTS)return EINVAL;
	if(dev->ff)return EEXIST;
	if(!(ff=zalloc(sizeof(*ff))))return ENOMEM;
	if(!(ff->effects=zalloc(max_effects*sizeof(*ff->effects)))||
		!(ff->owners=zalloc(max_effects*sizeof(*ff->owners)))){
		free(ff->effects);
		free(ff->owners);
		free(ff);
		return ENOMEM;
	}
	mutex_init(&ff->lock,"input-ff");
	memcpy(ff->ffbit,dev->ffbit,sizeof(ff->ffbit));
	ff->max_effects=max_effects;
	dev->ff=ff;
	dev->evbit[EV_FF/64U]|=BIT(EV_FF%64U);
	if(input_ff_supports(ff,FF_PERIODIC))
		dev->ffbit[FF_RUMBLE/64U]|=BIT(FF_RUMBLE%64U);
	return 0;
}

static int input_ff_owner_check(input_ff_device*ff,int effect_id,void*owner){
	if(!ff||effect_id<0||(unsigned)effect_id>=ff->max_effects||!ff->owners[effect_id])return EINVAL;
	if(!owner||ff->owners[effect_id]!=owner)return EACCES;
	return 0;
}

int input_ff_upload(input_dev*dev,input_ff_effect*effect,void*owner){
	input_ff_device*ff;
	input_ff_effect*old=NULL;
	int id,r;
	if(!dev||!(ff=dev->ff)||!effect)return ENODEV;
	if(!owner)return EACCES;
	if((r=input_ff_check_effect(dev,effect))!=0)return r;
	if((r=input_ff_compatible_effect(ff,effect))!=0)return r;
	if(!ff->upload||!ff->playback)return ENOTSUP;
	if((r=mutex_lock(&ff->lock))!=0)return r;
	if(effect->id==-1){
		for(id=0;id<(int)ff->max_effects;id++)if(!ff->owners[id])break;
		if(id>=(int)ff->max_effects){
			mutex_unlock(&ff->lock);
			return ENOSPC;
		}
		effect->id=(int16_t)id;
	}else{
		id=effect->id;
		if((r=input_ff_owner_check(ff,id,owner))!=0){
			mutex_unlock(&ff->lock);
			return r;
		}
		old=&ff->effects[id];
		if(!input_ff_effects_compatible(effect,old)){
			mutex_unlock(&ff->lock);
			return EINVAL;
		}
	}
	r=ff->upload(dev,effect,old);
	if(!r){
		ff->effects[id]=*effect;
		if(ff->effects[id].type==FF_PERIODIC)
			ff->effects[id].u.periodic.custom_data=NULL;
		ff->owners[id]=owner;
	}
	mutex_unlock(&ff->lock);
	return r;
}

int input_ff_erase(input_dev*dev,int effect_id,void*owner){
	input_ff_device*ff;
	int r,stop=0,erase=0;
	if(!dev||!(ff=dev->ff))return ENODEV;
	if((r=mutex_lock(&ff->lock))!=0)return r;
	if((r=input_ff_owner_check(ff,effect_id,owner))!=0){
		mutex_unlock(&ff->lock);
		return r;
	}
	if(ff->playback)stop=ff->playback(dev,(unsigned)effect_id,0);
	if(ff->erase)erase=ff->erase(dev,(unsigned)effect_id);
	ff->owners[effect_id]=NULL;
	memzero(&ff->effects[effect_id],sizeof(ff->effects[effect_id]));
	mutex_unlock(&ff->lock);
	return erase?:stop;
}

void input_ff_flush(input_dev*dev,void*owner){
	input_ff_device*ff;
	if(!dev||!(ff=dev->ff)||mutex_lock_uninterruptible(&ff->lock)!=0)return;
	for(unsigned id=0;id<ff->max_effects;id++)
		if(ff->owners[id]&&(!owner||ff->owners[id]==owner)){
			if(ff->playback)(void)ff->playback(dev,id,0);
			if(ff->erase)(void)ff->erase(dev,id);
			ff->owners[id]=NULL;
			memzero(&ff->effects[id],sizeof(ff->effects[id]));
		}
	mutex_unlock(&ff->lock);
}

void input_ff_destroy(input_dev*dev){
	input_ff_device*ff;
	if(!dev||!(ff=dev->ff))return;
	input_ff_flush(dev,NULL);
	dev->evbit[EV_FF/64U]&=~BIT(EV_FF%64U);
	if(ff->destroy)ff->destroy(ff);
	dev->ff=NULL;
	free(ff->private);
	free(ff->effects);
	free(ff->owners);
	free(ff);
}

int input_ff_event_owned(input_dev*dev,unsigned type,unsigned code,int value,
	void*owner){
	input_ff_device*ff;
	int r=0;
	if(type!=EV_FF)return 0;
	if(!dev||!(ff=dev->ff))return ENOSYS;
	if(mutex_lock_uninterruptible(&ff->lock)!=0)return EINTR;
	if(code==FF_GAIN){
		if(input_test_capability(dev,EV_FF,FF_GAIN)&&ff->set_gain&&value>=0&&value<=UINT16_MAX)
			ff->set_gain(dev,(uint16_t)value);
		mutex_unlock(&ff->lock);
		return r;
	}
	if(code==FF_AUTOCENTER){
		if(input_test_capability(dev,EV_FF,FF_AUTOCENTER)&&ff->set_autocenter&&
			value>=0&&value<=UINT16_MAX)ff->set_autocenter(dev,(uint16_t)value);
		mutex_unlock(&ff->lock);
		return r;
	}
	if(ff->playback&&code<ff->max_effects&&ff->owners[code]){
		if(!owner||ff->owners[code]!=owner)r=EACCES;
		else r=ff->playback(dev,code,value);
	}
	mutex_unlock(&ff->lock);
	return r;
}

int input_ff_event(input_dev*dev,unsigned type,unsigned code,int value){
	return input_ff_event_owned(dev,type,code,value,NULL);
}

int input_ff_play(input_dev*dev,int effect_id,int value,void*owner){
	input_ff_device*ff;
	int r;
	if(!dev||!(ff=dev->ff))return ENODEV;
	if((r=mutex_lock(&ff->lock))!=0)return r;
	if((r=input_ff_owner_check(ff,effect_id,owner))!=0||!ff->playback)
		r=r?:EOPNOTSUPP;
	else r=ff->playback(dev,(unsigned)effect_id,value);
	mutex_unlock(&ff->lock);
	return r;
}
