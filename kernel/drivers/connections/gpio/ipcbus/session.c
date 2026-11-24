/* SPDX-License-Identifier: LGPL-3.0-or-later */
/*
 * GPIO line groups requested over the object bus. A session owns one
 * exclusive group, applies the same configuration core as the character
 * device and publishes edges on its private Events channel.
 */
#define TAG "gpio-bus-session"

#include<defines.h>
#include<errno.h>
#include<stdint.h>
#include<stddef.h>
#include<stdbool.h>
#include<stdlib.h>
#include<string.h>
#include<stdio.h>
#include<kernel/core/log.h>
#include<kernel/core/system-state.h>
#include<kernel/crypt/hwrng.h>
#include<kernel/task/task.h>
#include<kernel/task/workqueue.h>
#include<kernel/ipc/ipcbus.h>
#include"../gpio-internal.h"
#include"gpio-bus.h"

struct session_config{
	uint64_t flags;
	uint64_t values;
	uint32_t debounce_us;
};

static void session_get(struct gpio_bus_session*session){
	__atomic_add_fetch(&session->refs,1,__ATOMIC_RELAXED);
}

static void session_put(struct gpio_bus_session*session){
	if(!session||__atomic_sub_fetch(&session->refs,1,__ATOMIC_ACQ_REL))return;
	free(session);
}

static bool session_closed(const struct gpio_bus_session*session){
	return __atomic_load_n(&session->closed,__ATOMIC_ACQUIRE)||
		__atomic_load_n(&session->destroying,__ATOMIC_ACQUIRE);
}

static uint64_t session_bias_flag(const char*name){
	if(!strcmp(name,"none"))return 0;
	if(!strcmp(name,"pull-up"))return GPIO_V2_LINE_FLAG_BIAS_PULL_UP;
	if(!strcmp(name,"pull-down"))return GPIO_V2_LINE_FLAG_BIAS_PULL_DOWN;
	if(!strcmp(name,"disabled"))return GPIO_V2_LINE_FLAG_BIAS_DISABLED;
	return UINT64_MAX;
}

static uint64_t session_drive_flag(const char*name){
	if(!strcmp(name,"push-pull"))return 0;
	if(!strcmp(name,"open-drain"))return GPIO_V2_LINE_FLAG_OPEN_DRAIN;
	if(!strcmp(name,"open-source"))return GPIO_V2_LINE_FLAG_OPEN_SOURCE;
	return UINT64_MAX;
}

static uint64_t session_edge_flag(const char*name){
	if(!strcmp(name,"none"))return 0;
	if(!strcmp(name,"rising"))return GPIO_V2_LINE_FLAG_EDGE_RISING;
	if(!strcmp(name,"falling"))return GPIO_V2_LINE_FLAG_EDGE_FALLING;
	if(!strcmp(name,"both"))return GPIO_V2_LINE_FLAG_EDGE_RISING|
		GPIO_V2_LINE_FLAG_EDGE_FALLING;
	return UINT64_MAX;
}

static const char*session_direction_name(uint64_t flags){
	return flags&GPIO_V2_LINE_FLAG_OUTPUT?"out":"in";
}

static int session_optional_bool(ipcbus_view view,const char*name,bool*out){
	ipcbus_view value=ipcbus_view_get(view,name);
	bool valid;
	if(!value.at)return 0;
	valid = ipcbus_view_bool(value, out);
	if (!valid)
		return EINVAL;
	return 1;
}

static int session_optional_string_flag(ipcbus_view view,const char*name,
	uint64_t(*flag)(const char*),uint64_t*out){
	ipcbus_view value=ipcbus_view_get(view,name);
	const char*name_value;
	uint64_t flags;
	if(!value.at)return 0;
	name_value = ipcbus_view_string(value, NULL);
	if (!name_value)
		return EINVAL;
	flags = flag(name_value);
	if (flags == UINT64_MAX)
		return EINVAL;
	*out=flags;
	return 1;
}

static bool session_key_allowed(const char*key,const char*const*extra,
	size_t nextra){
	for(size_t i=0;i<nextra;i++)if(!strcmp(key,extra[i]))return true;
	return false;
}

static int session_check_config_keys(ipcbus_view request,
	const char*const*extra,size_t nextra){
	static const char*const keys[]={"direction","values","active_low","bias",
		"drive","edge","debounce_us"};
	for(size_t i=0;i<ipcbus_view_count(request);i++){
		const char*key=ipcbus_view_key_at(request,i,NULL);
		bool found=false;
		if(!key)return EINVAL;
		for(size_t k=0;k<ARRAY_SIZE(keys);k++)if(!strcmp(key,keys[k])){
			found=true;
			break;
		}
		if(!found&&!session_key_allowed(key,extra,nextra))return EINVAL;
	}
	return 0;
}

static int session_parse_config(ipcbus_view request,unsigned count,
	bool with_values,const char*const*extra,size_t nextra,
	struct session_config*config){
	const char*direction;
	ipcbus_view values;
	int64_t debounce=0;
	uint64_t bias=0,drive=0,edge=0;
	bool active_low=false;
	int present,r;
	if(!request.at||ipcbus_view_type(request)!=IPCBUS_TYPE_MAP)return EINVAL;
	if((r=session_check_config_keys(request,extra,nextra)))return r;
	if(!(direction=gpio_bus_arg_string(request,"direction")))return EINVAL;
	if(!strcmp(direction,"in"))config->flags=GPIO_V2_LINE_FLAG_INPUT;
	else if(!strcmp(direction,"out"))config->flags=GPIO_V2_LINE_FLAG_OUTPUT;
	else return EINVAL;
	present = session_optional_bool(request, "active_low", &active_low);
	if (present > 1)
		return present;
	if(active_low)config->flags|=GPIO_V2_LINE_FLAG_ACTIVE_LOW;
	present = session_optional_string_flag(request, "bias", session_bias_flag,
		&bias);
	if (present > 1)
		return present;
	config->flags|=bias;
	present = session_optional_string_flag(request, "drive", session_drive_flag,
		&drive);
	if (present > 1)
		return present;
	config->flags|=drive;
	present = session_optional_string_flag(request, "edge", session_edge_flag,
		&edge);
	if (present > 1)
		return present;
	config->flags|=edge;
	values=ipcbus_view_get(request,"values");
	config->values=0;
	if(values.at){
		if(!with_values||!(config->flags&GPIO_V2_LINE_FLAG_OUTPUT))
			return EINVAL;
		if(ipcbus_view_count(values)!=count)return EINVAL;
		for(unsigned i=0;i<count;i++){
			bool bit;
			if(!ipcbus_view_bool(ipcbus_view_at(values,i),&bit))
				return EINVAL;
			if(bit)config->values|=1ULL<<i;
		}
	}
	if(ipcbus_view_get(request,"debounce_us").at&&
	   (r=gpio_bus_arg_int(request,"debounce_us",0,UINT32_MAX,
	   &debounce)))return r;
	config->debounce_us=(uint32_t)debounce;
	if((r=gpio_lease_validate_flags(config->flags)))return r;
	if(config->debounce_us&&!(config->flags&GPIO_V2_LINE_FLAG_INPUT))
		return EINVAL;
	return 0;
}

static int session_parse_offsets(ipcbus_view request,unsigned*count,
	uint32_t*offsets,gpio_chip*chip){
	ipcbus_view list=ipcbus_view_get(request,"offsets");
	size_t n;
	if(!list.at||ipcbus_view_type(list)!=IPCBUS_TYPE_ARRAY)return EINVAL;
	if(!(n=ipcbus_view_count(list))||n>GPIO_V2_LINES_MAX)return EINVAL;
	for(size_t i=0;i<n;i++){
		int64_t offset;
		if(!ipcbus_view_int(ipcbus_view_at(list,i),&offset)||
		   offset<0||offset>=chip->ngpio)return EINVAL;
		offsets[i]=(uint32_t)offset;
		for(size_t j=0;j<i;j++)if(offsets[j]==offsets[i])return EINVAL;
	}
	*count=(unsigned)n;
	return 0;
}

static int session_parse_consumer(ipcbus_view request,char*consumer,size_t size){
	ipcbus_view value=ipcbus_view_get(request,"consumer");
	size_t len;
	const char*name;
	if(!(name=ipcbus_view_string(value,&len)))return EINVAL;
	if(len>=size)return EINVAL;
	memcpy(consumer,name,len);
	consumer[len]=0;
	return 0;
}

static int session_parse_instance(ipcbus_kcall*call,struct gpio_bus_session*session){
	ipcbus_view request=ipcbus_kcall_request(call);
	int64_t instance;
	int r;
	if(!request.at||ipcbus_view_type(request)!=IPCBUS_TYPE_MAP)return EINVAL;
	if(!ipcbus_view_get(request,"instance").at)return EINVAL;
	if((r=gpio_bus_arg_int(request,"instance",1,INT32_MAX,&instance)))return r;
	if((uint32_t)instance!=session->instance)return ESTALE;
	return 0;
}

static void session_write_config(ipcbus_writer*w,uint64_t flags,
	uint32_t debounce_us){
	ipcbus_write_map_begin(w);
	ipcbus_write_key(w,"direction");
	ipcbus_write_string(w,session_direction_name(flags));
	ipcbus_write_key(w,"active_low");
	ipcbus_write_bool(w,!!(flags&GPIO_V2_LINE_FLAG_ACTIVE_LOW));
	ipcbus_write_key(w,"bias");
	ipcbus_write_string(w,gpio_bus_bias_name(flags));
	ipcbus_write_key(w,"drive");
	ipcbus_write_string(w,gpio_bus_drive_name(flags));
	ipcbus_write_key(w,"edge");
	ipcbus_write_string(w,gpio_bus_edge_name(flags));
	ipcbus_write_key(w,"debounce_us");
	ipcbus_write_int(w,debounce_us);
	ipcbus_write_map_end(w);
}

static void session_write_state(ipcbus_writer*w,struct gpio_bus_session*session){
	ipcbus_write_map_begin(w);
	ipcbus_write_key(w,"line_count");
	ipcbus_write_int(w,session->lease.count);
	ipcbus_write_key(w,"offsets");
	ipcbus_write_array_begin(w);
	for(unsigned i=0;i<session->lease.count;i++){
		gpio_desc*desc=session->lease.lines[i].desc;
		ipcbus_write_int(w,desc?gpiod_get_offset(desc):0);
	}
	ipcbus_write_array_end(w);
	ipcbus_write_key(w,"generation");
	ipcbus_write_int(w,session->generation);
	ipcbus_write_key(w,"lost");
	ipcbus_write_int(w,session->lost);
	ipcbus_write_map_end(w);
}

static int session_publish_state(struct gpio_bus_session*session){
	ipcbus_writer w;
	const void*data;
	size_t len;
	int r;
	if(!session->state)return 0;
	ipcbus_writer_init(&w,NULL,0);
	session_write_state(&w,session);
	if(!(r=w.error))r=ipcbus_writer_finish(&w,&data,&len);
	if(!r)r=ipcbus_kproperty_set(session->state,data,len);
	ipcbus_writer_fini(&w);
	return r;
}

static int session_publish_config(struct gpio_bus_session*session,
	uint64_t flags,uint32_t debounce_us){
	ipcbus_writer w;
	const void*data;
	size_t len;
	int r;
	ipcbus_writer_init(&w,NULL,0);
	session_write_config(&w,flags,debounce_us);
	if(!(r=w.error))r=ipcbus_writer_finish(&w,&data,&len);
	if(!r)r=ipcbus_kproperty_set(session->configuration,data,len);
	ipcbus_writer_fini(&w);
	if(!r)r=session_publish_state(session);
	return r;
}

static int session_apply_locked(struct gpio_bus_session*session,
	const struct session_config*config){
	uint64_t flags[GPIO_V2_LINES_MAX];
	uint32_t debounce[GPIO_V2_LINES_MAX];
	unsigned i;
	int r;
	if(session_closed(session)||!session->lease.count)return ENODEV;
	for(i=0;i<session->lease.count;i++){
		flags[i]=config->flags;
		debounce[i]=config->debounce_us;
	}
	if((r=gpio_lease_apply(&session->lease,flags,config->values,debounce)))
		return r;
	session->flags=config->flags;
	session->debounce_us=config->debounce_us;
	if(++session->generation>INT64_MAX)session->generation=1;
	return 0;
}

static void session_emit(void*priv,unsigned index,bool rising,uint64_t now){
	struct gpio_bus_session*session=priv;
	ipcbus_writer w;
	const void*data;
	size_t len;
	unsigned offset;
	int r;
	if(!session||session_closed(session))return;
	offset=gpiod_get_offset(session->lease.lines[index].desc);
	ipcbus_writer_init(&w,NULL,0);
	ipcbus_write_map_begin(&w);
	ipcbus_write_key(&w,"sequence");
	ipcbus_write_int(&w,__atomic_add_fetch(&session->sequence,1,
		__ATOMIC_RELAXED));
	ipcbus_write_key(&w,"offset");ipcbus_write_int(&w,offset);
	ipcbus_write_key(&w,"edge");
	ipcbus_write_string(&w,rising?"rising":"falling");
	ipcbus_write_key(&w,"monotonic_ns");ipcbus_write_int(&w,now);
	ipcbus_write_map_end(&w);
	if(!(r=w.error))r=ipcbus_writer_finish(&w,&data,&len);
	if(!r)r=ipcbus_kchannel_send(session->events,data,len);
	ipcbus_writer_fini(&w);
	if(r)__atomic_add_fetch(&session->lost,1,__ATOMIC_RELAXED);
}

static int session_event_worker(void*data){
	struct gpio_bus_session*session=data;
	for(;;){
		task_msleep(1);
		if(session_closed(session))break;
		spinlock_lock(&session->event_lock);
		if(session->stopping){
			spinlock_unlock(&session->event_lock);
			break;
		}
		spinlock_unlock(&session->event_lock);
		mutex_lock_uninterruptible(&session->io_lock);
		if(!session_closed(session))
			(void)gpio_lease_poll_edges(&session->lease,
				session_emit,session);
		mutex_unlock(&session->io_lock);
	}
	return 0;
}

static int session_config_review(ipcbus_kproperty*prop,ipcbus_view value,
	const ipcbus_sender*sender,void*priv){
	struct gpio_bus_session*session=priv;
	struct session_config config;
	int r;
	(void)prop;(void)sender;
	if((r=session_parse_config(value,session->lease.count,false,NULL,0,
	   &config)))return -r;
	mutex_lock_uninterruptible(&session->io_lock);
	if(!(r=session_apply_locked(session,&config)))
		r=session_publish_config(session,config.flags,config.debounce_us);
	mutex_unlock(&session->io_lock);
	return r?-r:1;
}

static int session_values_read(ipcbus_writer*w,const ipcbus_kread*read,
	void*priv){
	struct gpio_bus_session*session=priv;
	uint64_t values=0;
	int r;
	(void)read;
	mutex_lock_uninterruptible(&session->io_lock);
	if(session_closed(session))r=ENODEV;
	else r=gpio_lease_get_values(&session->lease,&values);
	mutex_unlock(&session->io_lock);
	if(r)return r;
	ipcbus_write_array_begin(w);
	for(unsigned i=0;i<session->lease.count;i++)
		ipcbus_write_bool(w,!!(values&(1ULL<<i)));
	ipcbus_write_array_end(w);
	return w->error;
}

static int session_capabilities_read(ipcbus_writer*w,const ipcbus_kread*read,
	void*priv){
	static const char*const properties[]={
		"OwnerBus","State","Configuration","Values","Capabilities",
	};
	static const char*const writable[]={"Configuration"};
	static const char*const methods[]={"SetValues","Reconfigure","Close"};
	static const char*const channels[]={"Events"};
	(void)read;(void)priv;
	gpio_bus_write_capabilities(w,properties,ARRAY_SIZE(properties),
		writable,ARRAY_SIZE(writable),methods,ARRAY_SIZE(methods),
		channels,ARRAY_SIZE(channels));
	return w->error;
}

static int session_parse_bits(ipcbus_view request,const char*name,
	unsigned count,uint64_t*out){
	ipcbus_view list=ipcbus_view_get(request,name);
	if(!list.at||ipcbus_view_type(list)!=IPCBUS_TYPE_ARRAY)return EINVAL;
	if(ipcbus_view_count(list)!=count)return EINVAL;
	*out=0;
	for(unsigned i=0;i<count;i++){
		bool bit;
		if(!ipcbus_view_bool(ipcbus_view_at(list,i),&bit))return EINVAL;
		if(bit)*out|=1ULL<<i;
	}
	return 0;
}

static int session_set_values_call(ipcbus_kcall*call,void*priv){
	static const char*const keys[]={"instance","mask","values"};
	struct gpio_bus_session*session=priv;
	ipcbus_view request=ipcbus_kcall_request(call);
	uint64_t mask,values;
	int r;
	if(!request.at||ipcbus_view_type(request)!=IPCBUS_TYPE_MAP)return -EINVAL;
	if((r=gpio_bus_check_keys(request,keys,ARRAY_SIZE(keys))))return -r;
	if((r=session_parse_instance(call,session)))return -r;
	if((r=session_parse_bits(request,"mask",session->lease.count,&mask)))
		return -r;
	if((r=session_parse_bits(request,"values",session->lease.count,&values)))
		return -r;
	mutex_lock_uninterruptible(&session->io_lock);
	if(session_closed(session))r=ENODEV;
	else r=gpio_lease_set_values(&session->lease,mask,values);
	mutex_unlock(&session->io_lock);
	return r?-r:0;
}

static int session_reconfigure_call(ipcbus_kcall*call,void*priv){
	static const char*const keys[]={"instance","configuration"};
	struct gpio_bus_session*session=priv;
	ipcbus_view request=ipcbus_kcall_request(call);
	struct session_config config;
	int r;
	if(!request.at||ipcbus_view_type(request)!=IPCBUS_TYPE_MAP)return -EINVAL;
	if((r=gpio_bus_check_keys(request,keys,ARRAY_SIZE(keys))))return -r;
	if((r=session_parse_instance(call,session)))return -r;
	if((r=session_parse_config(ipcbus_view_get(request,"configuration"),
	   session->lease.count,false,NULL,0,&config)))return -r;
	mutex_lock_uninterruptible(&session->io_lock);
	if(!(r=session_apply_locked(session,&config)))
		r=session_publish_config(session,config.flags,config.debounce_us);
	mutex_unlock(&session->io_lock);
	return r?-r:0;
}

static void session_queue_destroy(struct gpio_bus_session*session){
	if(!session)return;
	if(__atomic_exchange_n(&session->work_queued,true,__ATOMIC_ACQ_REL))
		return;
	session_get(session);
	if(!queue_work(system_wq,&session->destroy_work)){
		__atomic_store_n(&session->work_queued,false,__ATOMIC_RELEASE);
		session_put(session);
	}
}

static int session_close_call(ipcbus_kcall*call,void*priv){
	struct gpio_bus_session*session=priv;
	int r;
	if((r=session_parse_instance(call,session)))return -r;
	__atomic_store_n(&session->closed,true,__ATOMIC_RELEASE);
	session_queue_destroy(session);
	return 0;
}

static void session_objects_destroy(struct gpio_bus_session*session){
	ipcbus_kmethod_destroy(session->close);session->close=NULL;
	ipcbus_kmethod_destroy(session->reconfigure);session->reconfigure=NULL;
	ipcbus_kmethod_destroy(session->set_values);session->set_values=NULL;
	ipcbus_kchannel_destroy(session->events);session->events=NULL;
	ipcbus_kproperty_destroy(session->capabilities);session->capabilities=NULL;
	ipcbus_kproperty_destroy(session->values);session->values=NULL;
	ipcbus_kproperty_destroy(session->configuration);
	session->configuration=NULL;
	ipcbus_kproperty_destroy(session->state);session->state=NULL;
	ipcbus_kproperty_destroy(session->owner_bus_prop);
	session->owner_bus_prop=NULL;
}

static void session_teardown(struct gpio_bus_session*session){
	int code;
	__atomic_store_n(&session->closed,true,__ATOMIC_RELEASE);
	ipcbus_kwatch_cancel(session->watch);
	session->watch=NULL;
	spinlock_lock(&session->event_lock);
	session->stopping=true;
	spinlock_unlock(&session->event_lock);
	if(session->worker){
		task_join(session->worker,&code);
		session->worker=NULL;
	}
	session_objects_destroy(session);
	mutex_lock_uninterruptible(&session->io_lock);
	gpio_lease_release(&session->lease);
	mutex_unlock(&session->io_lock);
}

static void session_destroy_work(work_struct*work){
	struct gpio_bus_session*session=
		container_of_work(work,struct gpio_bus_session,destroy_work);
	gpio_bus_session_destroy(session);
}

void gpio_bus_session_destroy(struct gpio_bus_session*session){
	bool win,drop_list=false;
	if(!session)return;
	mutex_lock_uninterruptible(&gpio_bus_lock);
	win=!__atomic_exchange_n(&session->destroying,true,__ATOMIC_ACQ_REL);
	if(win&&session->linked){
		struct gpio_bus_session**at;
		for(at=&session->bus->sessions;*at&&*at!=session;at=&(*at)->next);
		if(*at)*at=session->next;
		session->next=NULL;
		session->linked=false;
		drop_list=true;
	}
	mutex_unlock(&gpio_bus_lock);
	if(win){
		session_teardown(session);
		complete_all(&session->destroy_done);
		if(drop_list)session_put(session);
	}else wait_for_completion(&session->destroy_done);
	session_put(session);
}

static void session_gone(uint64_t bus,void*priv){
	(void)bus;
	session_queue_destroy(priv);
}

static uint32_t gpio_session_serial;
static uint64_t gpio_session_salt;

static int session_objects_add(struct gpio_bus_session*session){
	ipcbus_writer w;
	const void*data;
	size_t len;
	int r;
	ipcbus_writer_init(&w,NULL,0);
	ipcbus_write_int(&w,session->owner_bus);
	if(!(r=w.error))r=ipcbus_writer_finish(&w,&data,&len);
	if(!r)r=ipcbus_kproperty_create_mode(session->path,"OwnerBus",
		IPCBUS_PROP_READONLY,0444,data,len,NULL,NULL,
		&session->owner_bus_prop);
	ipcbus_writer_fini(&w);
	if(r)return r;
	ipcbus_writer_init(&w,NULL,0);
	session_write_state(&w,session);
	if(!(r=w.error))r=ipcbus_writer_finish(&w,&data,&len);
	if(!r)r=ipcbus_kproperty_create_mode(session->path,"State",
		IPCBUS_PROP_READONLY,0444,data,len,NULL,NULL,&session->state);
	ipcbus_writer_fini(&w);
	if(r)return r;
	ipcbus_writer_init(&w,NULL,0);
	session_write_config(&w,session->flags,session->debounce_us);
	if(!(r=w.error))r=ipcbus_writer_finish(&w,&data,&len);
	if(!r)r=ipcbus_kproperty_create_mode(session->path,"Configuration",
		IPCBUS_PROP_REVIEW,0666,data,len,session_config_review,
		session,&session->configuration);
	ipcbus_writer_fini(&w);
	if(r)return r;
	if((r=ipcbus_kproperty_create_lazy(session->path,"Values",
	   IPCBUS_PROP_READONLY,0444,NULL,session_values_read,session,
	   &session->values)))return r;
	if((r=ipcbus_kproperty_create_lazy(session->path,"Capabilities",
	   IPCBUS_PROP_READONLY,0444,NULL,session_capabilities_read,session,
	   &session->capabilities)))return r;
	if((r=ipcbus_kchannel_create_mode(session->path,"Events",0444,
	   &session->events)))return r;
	if((r=ipcbus_kmethod_create_mode(session->path,"SetValues",0,0555,
	   session_set_values_call,session,&session->set_values)))return r;
	if((r=ipcbus_kmethod_create_mode(session->path,"Reconfigure",0,0555,
	   session_reconfigure_call,session,&session->reconfigure)))return r;
	if((r=ipcbus_kmethod_create_mode(session->path,"Close",0,0555,
	   session_close_call,session,&session->close)))return r;
	ipcbus_kproperty_set_owner_bus(session->owner_bus_prop,
		session->owner_bus);
	ipcbus_kproperty_set_owner_bus(session->state,session->owner_bus);
	ipcbus_kproperty_set_owner_bus(session->configuration,
		session->owner_bus);
	ipcbus_kproperty_set_owner_bus(session->values,session->owner_bus);
	ipcbus_kproperty_set_owner_bus(session->capabilities,
		session->owner_bus);
	ipcbus_kchannel_set_owner_bus(session->events,session->owner_bus);
	ipcbus_kmethod_set_owner_bus(session->set_values,session->owner_bus);
	ipcbus_kmethod_set_owner_bus(session->reconfigure,
		session->owner_bus);
	ipcbus_kmethod_set_owner_bus(session->close,session->owner_bus);
	return 0;
}

int gpio_bus_session_request(ipcbus_kcall*call,struct gpio_bus*bus){
	static const char*const keys[]={"instance","offsets","direction",
		"values","active_low","bias","drive","edge","debounce_us",
		"consumer"};
	ipcbus_view request=ipcbus_kcall_request(call);
	struct gpio_bus_session*session=NULL;
	struct session_config config;
	uint32_t offsets[GPIO_V2_LINES_MAX],debounce[GPIO_V2_LINES_MAX];
	uint64_t flags[GPIO_V2_LINES_MAX];
	char consumer[GPIO_MAX_NAME_SIZE];
	ipcbus_writer w;
	const void*data;
	size_t len;
	unsigned count=0;
	int64_t instance;
	int r,path_len;
	if(!request.at||ipcbus_view_type(request)!=IPCBUS_TYPE_MAP)
		return -EINVAL;
	if((r=gpio_bus_check_keys(request,keys,ARRAY_SIZE(keys))))return -r;
	if(!ipcbus_view_get(request,"instance").at)return -EINVAL;
	if((r=gpio_bus_arg_int(request,"instance",1,INT32_MAX,&instance)))
		return -r;
	if((r=session_parse_offsets(request,&count,offsets,bus->chip)))
		return -r;
	{
		static const char*const extra[]={"instance","offsets","consumer"};
		if((r=session_parse_config(request,count,true,extra,
		   ARRAY_SIZE(extra),&config)))return -r;
	}
	if((r=session_parse_consumer(request,consumer,sizeof(consumer))))
		return -r;
	mutex_lock_uninterruptible(&gpio_bus_lock);
	r=bus->removed?ENODEV:0;
	mutex_unlock(&gpio_bus_lock);
	if(!r&&(uint32_t)instance!=bus->instance)r=ESTALE;
	if(r)return -r;
	for(unsigned i=0;i<count;i++){
		flags[i]=config.flags;
		debounce[i]=config.debounce_us;
	}
	if(!(session=zalloc(sizeof(*session))))return -ENOMEM;
	mutex_init(&session->io_lock,"gpio-session");
	spinlock_init(&session->event_lock);
	completion_init(&session->destroy_done,"gpio-session-destroy");
	INIT_WORK(&session->destroy_work,session_destroy_work);
	session->refs=1;
	session->bus=bus;
	session->owner_bus=ipcbus_kcall_bus(call);
	session->flags=config.flags;
	session->debounce_us=config.debounce_us;
	session->generation=1;
	if((r=gpio_lease_claim(&session->lease,bus->chip,offsets,count,
	   consumer,flags,config.values,debounce,true))){
		free(session);
		return -r;
	}
	mutex_lock_uninterruptible(&gpio_bus_lock);
	if(bus->removed){r=ENODEV;goto fail_unlock;}
	while(!(session->instance=++gpio_session_serial));
	if(!gpio_session_salt){
		if(hwrng_read_random(&gpio_session_salt,sizeof(gpio_session_salt),
		   true))gpio_session_salt=0x9e3779b97f4a7c15ULL;
		if(!gpio_session_salt)gpio_session_salt=1;
	}
	session->token=((uint64_t)session->instance*0x9e3779b97f4a7c15ULL)^
		gpio_session_salt;
	path_len=snprintf(session->path,sizeof(session->path),
		"%s/session/%llx",bus->path,
		(unsigned long long)session->token);
	if(path_len<0||path_len>=(int)sizeof(session->path)){
		r=ENAMETOOLONG;
		goto fail_unlock;
	}
	if((r=session_objects_add(session)))goto fail_unlock;
	session->worker=task_create_kernel_ex("gpio-bus-event",
		session_event_worker,session,TASK_PRIORITY_DEFAULT,false);
	if(!session->worker){
		r=errno?:ENOMEM;
		goto fail_unlock;
	}
	if((r=task_start(session->worker))){
		task_free(session->worker);
		session->worker=NULL;
		goto fail_unlock;
	}
	session_get(session);
	session->next=bus->sessions;
	bus->sessions=session;
	session->linked=true;
	r=ipcbus_kcall_watch_bus(call,session_gone,session,&session->watch);
	if(r==EINVAL)r=0;
	if(r)goto fail_unlock;
	ipcbus_writer_init(&w,NULL,0);
	ipcbus_write_map_begin(&w);
	ipcbus_write_key(&w,"path");
	ipcbus_write_string(&w,session->path);
	ipcbus_write_key(&w,"instance");
	ipcbus_write_int(&w,session->instance);
	ipcbus_write_map_end(&w);
	if(!(r=w.error))r=ipcbus_writer_finish(&w,&data,&len);
	if(!r)r=ipcbus_kcall_reply(call,data,len);
	ipcbus_writer_fini(&w);
	if(r)goto fail_unlock;
	mutex_unlock(&gpio_bus_lock);
	session_put(session);
	return 0;
fail_unlock:
	mutex_unlock(&gpio_bus_lock);
	gpio_bus_session_destroy(session);
	return -r;
}
