/* SPDX-License-Identifier: LGPL-3.0-or-later */
#define TAG "cpufreq"
#include<errno.h>
#include<stdlib.h>
#include<string.h>
#include<stdio.h>
#include<kernel/core/irq.h>
#include<kernel/core/log.h>
#include<kernel/task/task-api.h>
#include<kernel/time/timer.h>
#include"cpufreq-domain.h"

static unsigned next_id;
static void sugov_update_idle_state(cpufreq_domain*d);

static dvfs_status status(cpufreq_domain*d){
	cpufreq_policy*p=&d->policy;
	return (dvfs_status){p->governor->name,"performance powersave schedutil",p->min,p->max,p->cur};
}

void cpufreq_policy_publish(cpufreq_domain*d){
	uint64_t actual;
	if(!d->policy_live)return;
	sugov_update_idle_state(d);
	if(d->ops->read_rate&&!d->ops->read_rate(d,&actual)&&actual&&actual<=INT64_MAX)
		d->policy.cur=actual;
	dvfs_status s=status(d);
	(void)dvfs_interface_update(&d->bus,&s);
}

static size_t target_opp(cpufreq_policy*p,uint64_t freq){
	cpufreq_domain*d=p->domain;
	size_t best=SIZE_MAX;
	freq=MAX(p->min,MIN(freq,p->max));
	for(size_t i=0;i<d->opp_count;i++){
		uint64_t hz=d->opps[i].frequency_hz;
		if(d->opps[i].boost&&!d->boost_enabled)continue;
		if(hz<p->min||hz>p->max)continue;
		best=i;
		if(hz>=freq)break;
	}
	return best;
}

static int target(cpufreq_policy*p,uint64_t freq){
	size_t index=target_opp(p,freq);
	return index==SIZE_MAX?ERANGE:cpufreq_set_opp_locked(p->domain,index);
}

int cpufreq_policy_recompute(cpufreq_domain*d){
	cpufreq_policy*p=&d->policy;
	uint64_t lo=0,hi=0,cap;
	if(d->firmware_limit>=d->opp_count)return ERANGE;
	cap=d->opps[d->firmware_limit].frequency_hz;
	for(size_t i=0;i<d->cpu_count&&d->cooling;i++){
		unsigned state=d->cooling[i].state;
		cap=MIN(cap,d->opps[d->opp_count-1-state].frequency_hz);
	}
	for(size_t i=0;i<d->opp_count;i++){
		uint64_t hz=d->opps[i].frequency_hz;
		if(d->opps[i].boost&&!d->boost_enabled)continue;
		if(hz>p->user_max||hz>cap)continue;
		hi=hz;
		if(!lo&&hz>=p->user_min)lo=hz;
	}
	if(!hi)return ERANGE;
	p->max=hi;
	p->min=lo?:hi;
	return 0;
}

static int performance(cpufreq_policy*p){return target(p,p->max);}
static int powersave(cpufreq_policy*p){return target(p,p->min);}
static void stop(cpufreq_policy*p){(void)p;}

unsigned sugov_update_single(sugov_cpu*s,uint64_t now,uint64_t busy){
	if(s->valid&&now>s->time&&busy>=s->busy){
		uint64_t elapsed=now-s->time;
		uint64_t used=MIN(busy-s->busy,elapsed);
		unsigned sample;
		while(elapsed>UINT32_MAX){elapsed>>=1;used>>=1;}
		sample=(unsigned)(used*1024/elapsed);
		s->util=sample>s->util?sample:(s->util*3+sample)/4;
	}
	s->time=now;
	s->busy=busy;
	s->valid=true;
	return s->util;
}

static uint64_t sugov_frequency(cpufreq_policy*p){
	unsigned util=0;
	for(size_t i=0;i<p->domain->cpu_count;i++)
		util=MAX(util,p->domain->samples[i].util);
	/* Scale busy-time utilisation against max frequency with interactive headroom. */
	return dvfs_scale(p->max*2,util,1024);
}

static int sugov_limits(cpufreq_policy*p){
	return target(p,sugov_frequency(p));
}

int sugov_update_shared(cpufreq_policy*p,uint64_t now){
	int r;
	if(now<p->last_update||now-p->last_update<p->rate_limit_ms)return 0;
	r=sugov_limits(p);
	if(!r)p->last_update=now;
	return r;
}

static int sugov_start(cpufreq_policy*p){
	cpufreq_domain*d=p->domain;
	for(size_t i=0;i<d->cpu_count;i++){
		uint64_t now,busy;
		d->samples[i]=(sugov_cpu){0};
		if(sched_cpu_busy_time(d->cpus[i]->index,&now,&busy))
			sugov_update_single(&d->samples[i],now,busy);
	}
	p->last_update=timer_read_milliseconds();
	d->policy_sampled=p->last_update;
	return target(p,p->cur);
}

static const cpufreq_governor governors[]={
	{.name="performance",.start=performance,.stop=stop,.limits=performance},
	{.name="powersave",.start=powersave,.stop=stop,.limits=powersave},
	{.name="schedutil",.start=sugov_start,.stop=stop,.limits=sugov_limits,.update=sugov_update_shared},
};

static const cpufreq_governor*find_governor(const char*name){
	if(name)for(size_t i=0;i<ARRAY_SIZE(governors);i++)
		if(!strcmp(name,governors[i].name))return &governors[i];
	return NULL;
}

static size_t sugov_floor(cpufreq_policy*p){
	return cpufreq_effective_opp(p->domain,target_opp(p,p->min));
}

static void sugov_update_idle_state(cpufreq_domain*d){
	bool needed=d->policy.governor->update&&d->ops->fast_switch&&!d->icc_count&&
		d->current_opp>sugov_floor(&d->policy);
	__atomic_store_n(&d->policy_idle_needed,needed,__ATOMIC_RELEASE);
}

static bool sugov_domain_idle(cpufreq_domain*d,const cpu*except){
	for(size_t i=0;i<d->cpu_count;i++)
		if(d->cpus[i]!=except&&sched_cpu_is_busy(d->cpus[i]->index))return false;
	return true;
}

static bool sugov_fast_switch(cpufreq_domain*d,size_t requested,size_t effective,uint64_t now){
	const cpufreq_opp*opp=&d->opps[effective];
	if(d->ops->fast_switch(d,opp->driver_index))return false;
	d->current_driver_index=opp->driver_index;
	d->current_opp=effective;
	d->requested_opp=requested;
	d->policy.cur=opp->frequency_hz;
	d->policy.last_update=now;
	sugov_update_idle_state(d);
	return true;
}

static void sugov_apply_idle(cpufreq_domain*d){
	cpufreq_policy*p=&d->policy;
	size_t requested=target_opp(p,p->min),floor=cpufreq_effective_opp(d,requested);
	if(floor!=SIZE_MAX&&d->current_opp>floor&&
		sugov_fast_switch(d,requested,floor,timer_read_milliseconds())){
		for(size_t i=0;i<d->cpu_count;i++)d->samples[i]=(sugov_cpu){0};
	}
}

static void policy_work(work_struct*w){
	cpufreq_domain*d=container_of(to_delayed_work(w),cpufreq_domain,policy_work);
	cpufreq_policy*p=&d->policy;
	mutex_lock_uninterruptible(&d->lock);
	bool idle=__atomic_exchange_n(&d->policy_idle_requested,false,__ATOMIC_ACQ_REL);
	if(d->policy_live&&p->governor->update){
		if(!d->ops->fast_switch||d->icc_count)
			(void)p->governor->update(p,timer_read_milliseconds());
		/* This worker can itself be running on a CPU that was idle. */
		else if(idle&&sugov_domain_idle(d,cpu_get_current()))
			sugov_apply_idle(d);
		cpufreq_policy_publish(d);
	}
	d->policy_pending=false;
	mutex_unlock(&d->lock);
}

static void sugov_sample(cpufreq_domain*d,uint64_t now){
	cpufreq_policy*p=&d->policy;
	size_t requested,effective;
	/* A scheduler update means the domain is busy again: cancel a delayed idle drop. */
	__atomic_exchange_n(&d->policy_idle_requested,false,__ATOMIC_ACQ_REL);
	if(!p->governor->update||d->policy_pending||
		now<d->policy_sampled||now<p->last_update||
		now-d->policy_sampled<p->rate_limit_ms||
		now-p->last_update<p->rate_limit_ms)return;
	d->policy_sampled=now;
	for(size_t i=0;i<d->cpu_count;i++){
		uint64_t time,busy;
		if(sched_cpu_busy_time(d->cpus[i]->index,&time,&busy))
			sugov_update_single(&d->samples[i],time,busy);
	}
	requested=target_opp(p,sugov_frequency(p));
	effective=cpufreq_effective_opp(d,requested);
	if(effective==SIZE_MAX)return;
	if(effective==d->current_opp){
		d->requested_opp=requested;
		return;
	}
	if(d->ops->fast_switch&&!d->icc_count&&
		!sugov_fast_switch(d,requested,effective,now))return;
	/* Publishing a transition to IPCBUS requires task context. */
	d->policy_pending=true;
	/* A cancelled idle drop may still be queued: sampling must not wait for its deadline. */
	(void)mod_delayed_work(system_wq,&d->policy_work,0);
}

void cpufreq_sched_update(cpu*processor){
	cpufreq_domain*d=cpufreq_domain_acquire_cpu(processor);
	uintn_t flags;
	if(!d)return;
	flags=irq_save();
	if(!mutex_trylock(&d->lock)){
		if(d->policy_live)sugov_sample(d,timer_read_milliseconds());
		mutex_unlock(&d->lock);
	}
	cpufreq_domain_release_cpu(d);
	irq_restore(flags);
}

void cpufreq_sched_idle(cpu*processor){
	cpufreq_domain*d=cpufreq_domain_acquire_cpu(processor);
	if(!d)return;
	/* Not lowered here: the next short burst must find the frequency still up. */
	if(__atomic_load_n(&d->policy_idle_needed,__ATOMIC_ACQUIRE)&&
		sugov_domain_idle(d,NULL)&&
		!__atomic_exchange_n(&d->policy_idle_requested,true,__ATOMIC_ACQ_REL))
		(void)schedule_delayed_work(&d->policy_work,100);
	cpufreq_domain_release_cpu(d);
}

static int set_governor(cpufreq_domain*d,const char*name){
	const cpufreq_governor*g=find_governor(name),*old=d->policy.governor;
	int r;
	if(!g)return EINVAL;
	old->stop(&d->policy);
	d->policy.governor=g;
	if((r=g->start(&d->policy))!=0){
		g->stop(&d->policy);
		d->policy.governor=old;
		int rollback=old->start(&d->policy);
		if(rollback){
			old->stop(&d->policy);
			d->policy.governor=&governors[1];
			int fallback=powersave(&d->policy);
			log_error("%s: governor rollback failed: %s; powersave: %s",
				d->name,strerror(rollback),strerror(fallback));
			r=rollback;
		}
	}
	return r;
}

static int set_limits(cpufreq_domain*d,uint64_t min,uint64_t max){
	cpufreq_policy*p=&d->policy;
	uint64_t old_min=p->user_min,old_max=p->user_max;
	bool found=false;
	int r;
	if(!min||min>max||max>d->opps[d->opp_count-1].frequency_hz||
		min<d->opps[0].frequency_hz)return ERANGE;
	for(size_t i=0;i<d->opp_count;i++)if(
		(!d->opps[i].boost||d->boost_enabled)&&
		d->opps[i].frequency_hz>=min&&d->opps[i].frequency_hz<=max
	)found=true;
	if(!found)return ERANGE;
	p->user_min=min;p->user_max=max;
	r=cpufreq_policy_recompute(d);
	if(!r)r=p->governor->limits(p);
	if(r){
		p->user_min=old_min;p->user_max=old_max;
		(void)cpufreq_policy_recompute(d);
	}
	return r;
}

static int bus_write(void*data,unsigned property,ipcbus_view value){
	cpufreq_domain*d=data;
	uint64_t min,max;
	int64_t freq;
	int r;
	const char*name;
	size_t len;
	mutex_lock_uninterruptible(&d->lock);
	if(!d->policy_live)r=ENODEV;
	else if(property==DVFS_GOVERNOR){
		name=ipcbus_view_string(value,&len);
		r=name&&strlen(name)==len?set_governor(d,name):EINVAL;
	}else if(property==DVFS_LIMITS){
		r=dvfs_parse_limits(value,&min,&max);
		if(!r)r=set_limits(d,min,max);
	}else if(!ipcbus_view_int(value,&freq)||freq<=0)r=EINVAL;
	else if(property==DVFS_MIN)r=set_limits(d,freq,d->policy.user_max);
	else if(property==DVFS_MAX)r=set_limits(d,d->policy.user_min,freq);
	else r=EINVAL;
	cpufreq_policy_publish(d);
	mutex_unlock(&d->lock);
	return r;
}

static int bus_cpus(void*data,ipcbus_writer*w){
	cpufreq_domain*d=data;
	ipcbus_write_array_begin(w);
	for(size_t i=0;i<d->cpu_count;i++)
		ipcbus_write_int(w,d->cpus[i]->index);
	ipcbus_write_array_end(w);
	return w->error;
}

static int bus_opps(void*data,ipcbus_writer*w){
	cpufreq_domain*d=data;
	ipcbus_write_array_begin(w);
	for(size_t i=0;i<d->opp_count;i++){
		const cpufreq_opp*opp=&d->opps[i];
		ipcbus_write_map_begin(w);
		ipcbus_write_key(w,"frequency_hz");
		ipcbus_write_int(w,opp->frequency_hz);
		ipcbus_write_key(w,"voltage_uv");
		if(opp->microvolt)ipcbus_write_int(w,opp->microvolt);
		else ipcbus_write_null(w);
		ipcbus_write_key(w,"boost");
		ipcbus_write_bool(w,opp->boost);
		ipcbus_write_key(w,"available");
		ipcbus_write_bool(w,!opp->boost||d->boost_enabled);
		ipcbus_write_map_end(w);
	}
	ipcbus_write_array_end(w);
	return w->error;
}

int cpufreq_set_governor(cpufreq_domain*d,const char*name){
	int r;
	if(!d)return EINVAL;
	if(dvfs_in_atomic())return EWOULDBLOCK;
	mutex_lock_uninterruptible(&d->lock);
	r=d->policy_live?set_governor(d,name):ENODEV;
	cpufreq_policy_publish(d);
	mutex_unlock(&d->lock);
	return r;
}

int cpufreq_set_limits(cpufreq_domain*d,uint64_t min,uint64_t max){
	int r;
	if(!d)return EINVAL;
	if(dvfs_in_atomic())return EWOULDBLOCK;
	mutex_lock_uninterruptible(&d->lock);
	r=d->policy_live?set_limits(d,min,max):ENODEV;
	cpufreq_policy_publish(d);
	mutex_unlock(&d->lock);
	return r;
}

int cpufreq_policy_get(cpufreq_domain*d,cpufreq_policy*p){
	if(!d||!p)return EINVAL;
	mutex_lock_uninterruptible(&d->lock);
	*p=d->policy;
	mutex_unlock(&d->lock);
	return 0;
}

const char*cpufreq_policy_path(cpufreq_domain*d){return d?d->bus.path:NULL;}

thermal_cooling_device*cpufreq_cooling_device(cpufreq_domain*d,size_t i){
	return d&&d->cooling&&i<d->cpu_count?&d->cooling[i].cooling:NULL;
}

static int cooling_max(thermal_cooling_device*c,unsigned*state){
	cpufreq_cooling*f=c->private;
	*state=(unsigned)f->domain->opp_count-1;
	return 0;
}

static int cooling_get(thermal_cooling_device*c,unsigned*state){
	cpufreq_cooling*f=c->private;
	*state=f->state;
	return 0;
}

static int cooling_set(thermal_cooling_device*c,unsigned state){
	cpufreq_cooling*f=c->private;
	cpufreq_domain*d=f->domain;
	unsigned old=f->state;
	size_t requested=d->requested_opp;
	int r;
	mutex_lock_uninterruptible(&d->lock);
	if(!d->policy_live){mutex_unlock(&d->lock);return ENODEV;}
	f->state=state;
	r=cpufreq_policy_recompute(d);
	if(!r)r=d->policy.governor->limits(&d->policy);
	if(r){f->state=old;(void)cpufreq_policy_recompute(d);}
	d->requested_opp=requested;
	cpufreq_policy_publish(d);
	mutex_unlock(&d->lock);
	return r;
}

static const thermal_cooling_device_ops cooling_ops={
	.get_max_state=cooling_max,.get_cur_state=cooling_get,.set_cur_state=cooling_set,
};

int cpufreq_policy_init(cpufreq_domain*d){
	cpufreq_policy*p=&d->policy;
	unsigned id=__atomic_fetch_add(&next_id,1,__ATOMIC_RELAXED);
	dvfs_status s;
	int r,cleanup;
	INIT_DELAYED_WORK(&d->policy_work,policy_work);
	*p=(cpufreq_policy){.domain=d,.rate_limit_ms=4,
		.user_min=d->opps[0].frequency_hz,
		.user_max=d->opps[d->opp_count-1].frequency_hz,
		.cur=d->opps[d->current_opp].frequency_hz,
		/* Android bootloaders prepend their own governor choice; ours is fixed. */
		.governor=&governors[2]};
	if(d->opp_count>UINT_MAX||d->cpu_count>SIZE_MAX/sizeof(*d->cooling))return EOVERFLOW;
	d->samples=zalloc(d->cpu_count*sizeof(*d->samples));
	d->cooling=zalloc(d->cpu_count*sizeof(*d->cooling));
	if(!d->samples||!d->cooling){r=ENOMEM;goto fail;}
	if((r=cpufreq_policy_recompute(d))!=0)goto fail;
	snprintf(d->bus.path,sizeof(d->bus.path),"/kernel/cpufreq/policy%u",id);
	d->bus.write=bus_write;d->bus.data=d;
	d->bus.device=d->dev;
	d->bus.read_cpus=bus_cpus;d->bus.read_opps=bus_opps;
	s=status(d);
	if((r=dvfs_interface_register(&d->bus,&s))!=0)goto fail;
	for(size_t i=0;i<d->cpu_count;i++){
		cpufreq_cooling*f=&d->cooling[i];
		uint32_t cells;
		f->domain=d;
		f->dev.of=d->cpus[i]->of;
		snprintf(f->dev.id,sizeof(f->dev.id),"cpufreq-%u-cpu%zu",id,i);
		f->cooling=(thermal_cooling_device){.name=f->dev.id,.dev=&f->dev,.ops=&cooling_ops,.private=f};
		if(of_read_u32(&f->dev.of,"#cooling-cells",&cells)!=0||cells!=2)continue;
		if((r=thermal_cooling_device_register(&f->cooling))!=0)goto fail;
	}
	mutex_lock_uninterruptible(&d->lock);
	__atomic_store_n(&d->policy_live,true,__ATOMIC_RELEASE);
	r=p->governor->start(p);
	cpufreq_policy_publish(d);
	mutex_unlock(&d->lock);
	if(!r)return 0;
	fail:
	cleanup=cpufreq_policy_exit(d);
	if(cleanup)log_error("%s: policy cleanup failed: %s",d->name,strerror(cleanup));
	return cleanup?:r;
}

int cpufreq_policy_exit(cpufreq_domain*d){
	int r,error=0;
	mutex_lock_uninterruptible(&d->lock);
	__atomic_store_n(&d->policy_live,false,__ATOMIC_RELEASE);
	mutex_unlock(&d->lock);
	cpufreq_domain_sync_cpu(d);
	cancel_delayed_work_sync(&d->policy_work);
	for(size_t i=d->cpu_count;d->cooling&&i>0;i--)
		if(d->cooling[i-1].cooling.registered&&
			(r=thermal_cooling_device_unregister(&d->cooling[i-1].cooling))!=0&&!error)error=r;
	dvfs_interface_unregister(&d->bus);
	if(error)return error;
	mutex_lock_uninterruptible(&d->lock);
	free(d->cooling);d->cooling=NULL;
	free(d->samples);d->samples=NULL;
	mutex_unlock(&d->lock);
	return 0;
}
