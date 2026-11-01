/* SPDX-License-Identifier: GPL-2.0-only */
#include<defines.h>
#include<errno.h>
#include<limits.h>
#include<stdlib.h>
#include<string.h>
#include<kernel/power/pwrseq.h>
#include<kernel/task/sync.h>

#define PWRSEQ_MAX_UNITS 32U
#define PWRSEQ_MAX_TARGETS 32U

struct pwrseq_unit{
	const struct pwrseq_unit_data*data;
	unsigned refs;
};

struct pwrseq_device{
	struct pwrseq_device*next;
	struct pwrseq_config config;
	mutex lock;
	struct pwrseq_unit units[PWRSEQ_MAX_UNITS];
	unsigned count,descs;
};

struct pwrseq_desc{
	struct pwrseq_device*pwrseq;
	const struct pwrseq_target_data*target;
	uint32_t required,active,acquired;
	unsigned users;
};

static mutex providers_lock=mutex_initiator("pwrseq-providers");
static struct pwrseq_device*providers;

static bool provider_ready(struct pwrseq_device*p){
	device*dev=p->config.parent;
	return !dev->unregistering&&!dev->remove_pending&&
		(dev->status==DEVICE_STARTED||dev->status==DEVICE_PROBING);
}

static int unit_index(struct pwrseq_device*p,const struct pwrseq_unit_data*data){
	for(unsigned i=0;i<p->count;i++)if(p->units[i].data==data)return i;
	return -1;
}

static int add_unit(struct pwrseq_device*p,const struct pwrseq_unit_data*data,
	const struct pwrseq_unit_data**path,unsigned depth){
	if(!data||!data->name)return EINVAL;
	for(unsigned i=0;i<depth;i++)if(path[i]==data)return ELOOP;
	if(unit_index(p,data)>=0)return 0;
	if(depth==PWRSEQ_MAX_UNITS)return E2BIG;
	path[depth]=data;
	if(data->deps)for(unsigned i=0;data->deps[i];i++){
		if(i==PWRSEQ_MAX_UNITS)return E2BIG;
		int r=add_unit(p,data->deps[i],path,depth+1);
		if(r)return r;
	}
	if(p->count==PWRSEQ_MAX_UNITS)return E2BIG;
	p->units[p->count++].data=data;
	return 0;
}

static uint32_t unit_mask(struct pwrseq_device*p,const struct pwrseq_unit_data*data){
	uint32_t mask=1U<<unit_index(p,data);
	if(data->deps)for(unsigned i=0;data->deps[i];i++)mask|=unit_mask(p,data->deps[i]);
	return mask;
}

struct pwrseq_device*pwrseq_device_register(const struct pwrseq_config*config){
	const struct pwrseq_unit_data*path[PWRSEQ_MAX_UNITS];
	struct pwrseq_device*p;
	int r=EINVAL;
	if(!config||!config->parent||!config->match||!config->targets||!config->targets[0])goto fail;
	if(!(p=zalloc(sizeof(*p)))){r=ENOMEM;goto fail;}
	p->config=*config;
	mutex_init(&p->lock,"pwrseq-state");
	for(unsigned i=0;config->targets[i];i++){
		const struct pwrseq_target_data*target=config->targets[i];
		if(i==PWRSEQ_MAX_TARGETS){r=E2BIG;goto release;}
		if(!target->name){r=EINVAL;goto release;}
		for(unsigned j=0;j<i;j++)if(!strcmp(target->name,config->targets[j]->name)){
			r=EEXIST;
			goto release;
		}
		if((r=add_unit(p,target->unit,path,0)))goto release;
	}
	if((r=mutex_lock(&providers_lock)))goto release;
	for(struct pwrseq_device*at=providers;at;at=at->next)if(at->config.parent==config->parent){
		mutex_unlock(&providers_lock);
		r=EEXIST;
		goto release;
	}
	p->next=providers;
	providers=p;
	mutex_unlock(&providers_lock);
	return p;
release:
	free(p);
fail:
	errno=r;
	return NULL;
}

int pwrseq_device_unregister(struct pwrseq_device*p){
	int r;
	if(!p)return EINVAL;
	if((r=mutex_lock(&providers_lock)))return r;
	if(p->descs)r=EBUSY;
	else{
		struct pwrseq_device**at=&providers;
		while(*at&&*at!=p)at=&(*at)->next;
		if(!*at)r=ENOENT;
		else *at=p->next;
	}
	mutex_unlock(&providers_lock);
	if(!r)free(p);
	return r;
}

void*pwrseq_device_get_drvdata(struct pwrseq_device*p){return p->config.drvdata;}
device*pwrseq_to_device(struct pwrseq_desc*d){return d->pwrseq->config.parent;}

struct pwrseq_desc*pwrseq_get(device*dev,const char*target){
	struct pwrseq_desc*d;
	int r=EPROBE_DEFER;
	if(!dev||!target){errno=EINVAL;return NULL;}
	if(!(d=zalloc(sizeof(*d)))){errno=ENOMEM;return NULL;}
	if((r=mutex_lock(&providers_lock)))goto fail;
	r=EPROBE_DEFER;
	for(struct pwrseq_device*p=providers;p;p=p->next){
		if(!provider_ready(p))continue;
		int match=p->config.match(p,dev);
		if(match<0){r=-match;break;}
		if(!match)continue;
		for(unsigned i=0;p->config.targets[i];i++){
			const struct pwrseq_target_data*t=p->config.targets[i];
			if(strcmp(target,t->name))continue;
			if(d->pwrseq){r=EEXIST;goto unlock;}
			if(p->descs==UINT_MAX){r=EOVERFLOW;goto unlock;}
			d->pwrseq=p;
			d->target=t;
			d->required=unit_mask(p,t->unit);
			r=0;
		}
	}
unlock:
	if(!r)d->pwrseq->descs++;
	mutex_unlock(&providers_lock);
	if(!r)return d;
fail:
	free(d);
	errno=r;
	return NULL;
}

int pwrseq_put(struct pwrseq_desc*d){
	int r;
	if(!d)return EINVAL;
	if((r=mutex_lock(&d->pwrseq->lock)))return r;
	r=d->users||d->acquired?EBUSY:0;
	mutex_unlock(&d->pwrseq->lock);
	if(r)return r;
	if((r=mutex_lock(&providers_lock)))return r;
	d->pwrseq->descs--;
	mutex_unlock(&providers_lock);
	free(d);
	return 0;
}

static int disable_units(struct pwrseq_desc*d){
	struct pwrseq_device*p=d->pwrseq;
	for(unsigned i=p->count;i;i--){
		uint32_t bit=1U<<(i-1);
		struct pwrseq_unit*u=&p->units[i-1];
		if(!(d->acquired&bit))continue;
		if(u->refs==1&&u->data->disable){
			int r=u->data->disable(p);
			if(r)return r;
		}
		u->refs--;
		d->active&=~bit;
		d->acquired&=~bit;
	}
	return 0;
}

int pwrseq_enable(struct pwrseq_desc*d){
	int r;
	if(!d)return EINVAL;
	struct pwrseq_device*p=d->pwrseq;
	if((r=mutex_lock(&p->lock)))return r;
	if(!provider_ready(p)){r=ENODEV;goto done;}
	if(d->users){
		if(d->users==UINT_MAX)r=EOVERFLOW;
		else d->users++;
		goto done;
	}
	if(d->acquired){r=EBUSY;goto done;}
	for(unsigned i=0;i<p->count;i++){
		uint32_t bit=1U<<i;
		struct pwrseq_unit*u=&p->units[i];
		if(!(d->required&bit))continue;
		if(u->refs==UINT_MAX){r=EOVERFLOW;goto rollback;}
		u->refs++;
		d->acquired|=bit;
		if(u->refs==1&&u->data->enable&&(r=u->data->enable(p)))goto rollback;
		d->active|=bit;
	}
	if(d->target->post_enable&&(r=d->target->post_enable(p)))goto rollback;
	d->users=1;
	goto done;
rollback:
	{
		int undo=disable_units(d);
		if(undo)r=undo;
	}
done:
	mutex_unlock(&p->lock);
	return r;
}

int pwrseq_disable(struct pwrseq_desc*d){
	int r;
	if(!d)return EINVAL;
	if((r=mutex_lock(&d->pwrseq->lock)))return r;
	if(d->users>1)d->users--;
	else{
		d->users=0;
		r=disable_units(d);
	}
	mutex_unlock(&d->pwrseq->lock);
	return r;
}

int pwrseq_get_state(struct pwrseq_desc*d){
	int state,r;
	if(!d)return -EINVAL;
	if((r=mutex_lock(&d->pwrseq->lock)))return -r;
	state=d->users?PWRSEQ_STATE_ON:d->acquired?PWRSEQ_STATE_UNKNOWN:PWRSEQ_STATE_OFF;
	mutex_unlock(&d->pwrseq->lock);
	return state;
}
