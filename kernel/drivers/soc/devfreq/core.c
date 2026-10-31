/* SPDX-License-Identifier: LGPL-3.0-or-later */
#include<defines.h>
#include<assert.h>
#include<errno.h>
#include<limits.h>
#include<stdint.h>
#include<stddef.h>
#include<stdbool.h>
#include<stdlib.h>
#include<string.h>
#include<stdio.h>
#include<kernel/core/driver.h>
#include<kernel/core/of.h>
#include<kernel/sensors/thermal.h>
#include<kernel/soc/devfreq.h>
#include<kernel/task/workqueue.h>

struct devfreq{
	device*dev;
	devfreq_dev_profile profile;
	const devfreq_governor*governor;
	void*data;
	uint64_t*freq_table;
	uint64_t min,max,cur,user_min,user_max;
	unsigned cooling_state;
	mutex lock;
	delayed_work work;
	dvfs_interface bus;
	thermal_cooling_device cooling;
	bool live;
};

static unsigned next_id;

static int performance(devfreq*df,uint64_t*freq){*freq=df->max;return 0;}
static int powersave(devfreq*df,uint64_t*freq){*freq=df->min;return 0;}

static int simple_ondemand(devfreq*df,uint64_t*freq){
	devfreq_dev_status s={0};
	uint64_t busy,total;
	unsigned load;
	int r;
	if(!df->profile.get_dev_status)return ENOTSUP;
	if((r=df->profile.get_dev_status(df,&s))!=0)return r;
	if(s.busy_time>s.total_time)return EINVAL;
	if(!s.total_time||!s.current_frequency){*freq=df->max;return 0;}
	busy=s.busy_time;total=s.total_time;
	while(total>UINT32_MAX){total>>=1;busy>>=1;}
	load=(unsigned)(busy*100/total);
	if(load>90)*freq=df->max;
	else if(load>85)*freq=s.current_frequency;
	else *freq=dvfs_scale(s.current_frequency,load,88);
	return 0;
}

static const devfreq_governor governors[]={
	{.name="performance",.get_target_freq=performance},
	{.name="powersave",.get_target_freq=powersave},
	{.name="simple_ondemand",.get_target_freq=simple_ondemand,.polling=true},
};

static const devfreq_governor*find_governor(const char*name){
	if(name)for(size_t i=0;i<ARRAY_SIZE(governors);i++)
		if(!strcmp(name,governors[i].name))return &governors[i];
	return NULL;
}

static dvfs_status status(devfreq*df){
	return (dvfs_status){df->governor->name,"performance powersave simple_ondemand",
		df->min,df->max,df->cur};
}

static void publish(devfreq*df){
	if(!df->live)return;
	dvfs_status s=status(df);
	(void)dvfs_interface_update(&df->bus,&s);
}

static void limits(devfreq*df){
	uint64_t cap=df->freq_table[df->profile.max_state-1-df->cooling_state];
	uint64_t lo=0,hi=0;
	for(size_t i=0;i<df->profile.max_state;i++){
		uint64_t hz=df->freq_table[i];
		if(hz>df->user_max||hz>cap)continue;
		hi=hz;
		if(!lo&&hz>=df->user_min)lo=hz;
	}
	df->max=hi;df->min=lo?:hi;
}

static int target(devfreq*df,uint64_t freq){
	uint64_t selected=0;
	int r;
	freq=MAX(df->min,MIN(freq,df->max));
	for(size_t i=0;i<df->profile.max_state;i++){
		uint64_t hz=df->freq_table[i];
		if(hz<df->min||hz>df->max)continue;
		selected=hz;
		if(hz>=freq)break;
	}
	if(!selected)return ERANGE;
	if(selected!=df->cur){
		if((r=df->profile.target(df,selected))!=0)return r;
		df->cur=selected;
	}
	if(df->profile.get_cur_freq){
		uint64_t actual;
		/* A failed readback must not undo limits after a successful target. */
		if(!df->profile.get_cur_freq(df,&actual)&&actual&&actual<=INT64_MAX)
			df->cur=actual;
	}
	return 0;
}

static int update(devfreq*df){
	uint64_t freq;
	int r=df->governor->get_target_freq(df,&freq);
	return r?:target(df,freq);
}

static void monitor(work_struct*w){
	devfreq*df=container_of(to_delayed_work(w),devfreq,work);
	mutex_lock_uninterruptible(&df->lock);
	if(df->live&&df->governor->polling){
		(void)update(df);
		publish(df);
		schedule_delayed_work(&df->work,df->profile.polling_ms);
	}
	mutex_unlock(&df->lock);
}

static int set_governor(devfreq*df,const char*name){
	const devfreq_governor*g=find_governor(name),*old=df->governor;
	int r;
	if(!g)return EINVAL;
	if(g->polling&&!df->profile.get_dev_status)return ENOTSUP;
	cancel_delayed_work(&df->work);
	df->governor=g;
	r=update(df);
	if(r)df->governor=old;
	if(df->governor->polling)schedule_delayed_work(&df->work,df->profile.polling_ms);
	return r;
}

static int set_limits(devfreq*df,uint64_t min,uint64_t max){
	uint64_t old_min=df->user_min,old_max=df->user_max;
	bool found=false;
	int r;
	if(!min||min>max||min<df->freq_table[0]||
		max>df->freq_table[df->profile.max_state-1])return ERANGE;
	for(size_t i=0;i<df->profile.max_state;i++)
		if(df->freq_table[i]>=min&&df->freq_table[i]<=max)found=true;
	if(!found)return ERANGE;
	df->user_min=min;df->user_max=max;
	limits(df);
	r=update(df);
	if(r){df->user_min=old_min;df->user_max=old_max;limits(df);}
	return r;
}

static int bus_write(void*data,unsigned property,ipcbus_view value){
	devfreq*df=data;
	const char*name;
	size_t len;
	uint64_t min,max;
	int64_t freq;
	int r;
	mutex_lock_uninterruptible(&df->lock);
	if(!df->live)r=ENODEV;
	else if(property==DVFS_GOVERNOR){
		name=ipcbus_view_string(value,&len);
		r=name&&strlen(name)==len?set_governor(df,name):EINVAL;
	}else if(property==DVFS_LIMITS){
		r=dvfs_parse_limits(value,&min,&max);
		if(!r)r=set_limits(df,min,max);
	}else if(!ipcbus_view_int(value,&freq)||freq<=0)r=EINVAL;
	else if(property==DVFS_MIN)r=set_limits(df,freq,df->user_max);
	else if(property==DVFS_MAX)r=set_limits(df,df->user_min,freq);
	else r=EINVAL;
	publish(df);
	mutex_unlock(&df->lock);
	return r;
}

static int bus_opps(void*data,ipcbus_writer*w){
	devfreq*df=data;
	ipcbus_write_array_begin(w);
	for(size_t i=0;i<df->profile.max_state;i++){
		ipcbus_write_map_begin(w);
		ipcbus_write_key(w,"frequency_hz");
		ipcbus_write_int(w,df->freq_table[i]);
		ipcbus_write_key(w,"voltage_uv");
		ipcbus_write_null(w);
		ipcbus_write_key(w,"boost");
		ipcbus_write_bool(w,false);
		ipcbus_write_key(w,"available");
		ipcbus_write_bool(w,true);
		ipcbus_write_map_end(w);
	}
	ipcbus_write_array_end(w);
	return w->error;
}

int devfreq_set_governor(devfreq*df,const char*name){
	int r;
	if(!df)return EINVAL;
	if(dvfs_in_atomic())return EWOULDBLOCK;
	mutex_lock_uninterruptible(&df->lock);
	r=df->live?set_governor(df,name):ENODEV;
	publish(df);
	mutex_unlock(&df->lock);
	return r;
}

int devfreq_set_limits(devfreq*df,uint64_t min,uint64_t max){
	int r;
	if(!df)return EINVAL;
	if(dvfs_in_atomic())return EWOULDBLOCK;
	mutex_lock_uninterruptible(&df->lock);
	r=df->live?set_limits(df,min,max):ENODEV;
	publish(df);
	mutex_unlock(&df->lock);
	return r;
}

int devfreq_update(devfreq*df){
	int r;
	if(!df)return EINVAL;
	if(dvfs_in_atomic())return EWOULDBLOCK;
	mutex_lock_uninterruptible(&df->lock);
	r=df->live?update(df):ENODEV;
	publish(df);
	mutex_unlock(&df->lock);
	return r;
}

int devfreq_get_status(devfreq*df,dvfs_status*s){
	if(!df||!s)return EINVAL;
	mutex_lock_uninterruptible(&df->lock);
	*s=status(df);
	mutex_unlock(&df->lock);
	return 0;
}

void*devfreq_get_drvdata(devfreq*df){return df?df->data:NULL;}
const char*devfreq_path(devfreq*df){return df?df->bus.path:NULL;}
thermal_cooling_device*devfreq_cooling_device(devfreq*df){return df?&df->cooling:NULL;}

static int cooling_max(thermal_cooling_device*c,unsigned*state){
	devfreq*df=c->private;
	*state=(unsigned)df->profile.max_state-1;
	return 0;
}

static int cooling_get(thermal_cooling_device*c,unsigned*state){
	devfreq*df=c->private;
	*state=df->cooling_state;
	return 0;
}

static int cooling_set(thermal_cooling_device*c,unsigned state){
	devfreq*df=c->private;
	unsigned old=df->cooling_state;
	int r;
	mutex_lock_uninterruptible(&df->lock);
	df->cooling_state=state;
	limits(df);
	/* Cooling must work even when utilisation sampling fails. */
	r=target(df,df->cur);
	if(!r)(void)update(df);
	else{df->cooling_state=old;limits(df);}
	publish(df);
	mutex_unlock(&df->lock);
	return r;
}

static const thermal_cooling_device_ops cooling_ops={
	.get_max_state=cooling_max,.get_cur_state=cooling_get,.set_cur_state=cooling_set,
};

devfreq*devfreq_add_device(device*dev,const devfreq_dev_profile*profile,
	const char*governor,void*data){
	const devfreq_governor*g=find_governor(governor?:"performance");
	devfreq*df;
	dvfs_status s;
	uint32_t cells;
	unsigned id;
	int r;
	if(!dev||!profile||!g||!profile->target||!profile->freq_table||
		!profile->max_state||profile->max_state>UINT_MAX||
		profile->max_state>SIZE_MAX/sizeof(uint64_t)||
		(g->polling&&!profile->get_dev_status))EPRET(EINVAL);
	for(size_t i=0;i<profile->max_state;i++)
		if(!profile->freq_table[i]||profile->freq_table[i]>INT64_MAX||
			(i&&profile->freq_table[i]<=profile->freq_table[i-1]))EPRET(EINVAL);
	df=zalloc(sizeof(*df));
	if(!df)EPRET(ENOMEM);
	df->dev=dev;df->profile=*profile;df->governor=g;df->data=data;
	mutex_init(&df->lock,"devfreq");
	INIT_DELAYED_WORK(&df->work,monitor);
	df->freq_table=memdup(profile->freq_table,profile->max_state*sizeof(uint64_t));
	if(!df->freq_table){r=ENOMEM;goto fail;}
	df->profile.freq_table=df->freq_table;
	df->profile.polling_ms=profile->polling_ms?:50;
	df->user_min=df->freq_table[0];df->user_max=df->freq_table[profile->max_state-1];
	limits(df);
	if(profile->get_cur_freq&&(r=profile->get_cur_freq(df,&df->cur))!=0)goto fail;
	id=__atomic_fetch_add(&next_id,1,__ATOMIC_RELAXED);
	snprintf(df->bus.path,sizeof(df->bus.path),"/kernel/devfreq/device%u",id);
	df->bus.write=bus_write;df->bus.data=df;
	df->bus.device=dev;df->bus.read_opps=bus_opps;
	s=status(df);
	if((r=dvfs_interface_register(&df->bus,&s))!=0)goto fail;
	df->cooling=(thermal_cooling_device){.name=df->bus.path,.dev=dev,.ops=&cooling_ops,.private=df};
	if(of_read_u32(&dev->of,"#cooling-cells",&cells)==0&&cells==2)
		if((r=thermal_cooling_device_register(&df->cooling))!=0)goto fail;
	mutex_lock_uninterruptible(&df->lock);
	df->live=true;
	r=set_governor(df,g->name);
	publish(df);
	mutex_unlock(&df->lock);
	if(r)goto fail;
	return df;
fail:
	(void)devfreq_remove_device(df);
	SETERR(r);
	return NULL;
}

int devfreq_remove_device(devfreq*df){
	int r;
	if(!df)return EINVAL;
	mutex_lock_uninterruptible(&df->lock);
	df->live=false;
	mutex_unlock(&df->lock);
	cancel_delayed_work_sync(&df->work);
	if(df->cooling.registered&&(r=thermal_cooling_device_unregister(&df->cooling))!=0)return r;
	dvfs_interface_unregister(&df->bus);
	free(df->freq_table);
	free(df);
	return 0;
}
