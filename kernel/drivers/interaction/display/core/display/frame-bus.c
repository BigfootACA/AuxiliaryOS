/* SPDX-License-Identifier: LGPL-3.0-or-later */
#include"display-core.h"
#include<kernel/interaction/display/display-frame.h>
#include"present-bus.h"
#include<kernel/interaction/display/display-endpoint.h>
#include<kernel/ipc/ipcbus.h>
#include<kernel/soc/cpu.h>
#include<kernel/video/window-present.h>

typedef struct frame_bus frame_bus;
typedef struct frame_bus_client frame_bus_client;
typedef struct frame_bus_property frame_bus_property;
typedef struct frame_present_method frame_present_method;
struct frame_present_method{
	frame_present_method*next;
	frame_bus*output;
	const char*name;
	ipcbus_kmethod*method;
};
struct frame_bus_property{
	frame_bus_property*next;
	frame_bus*output;
	const char*key;
	ipcbus_kproperty*property;
};
struct frame_bus_client{
	frame_bus_client*next;
	frame_bus*output;
	display_frame_listener listener;
	display_present_bus*presents;
	ipcbus_kwatch*watch;
	uint64_t bus,id;
	uint64_t rate_owner_epoch;
	unsigned refs;
	bool closing;
};

struct frame_bus{
	frame_bus*next;
	device*dev;
	uint64_t id,next_client;
	char path[96];
	mutex lock;
	frame_bus_client*clients;
	unsigned client_users;
	completion clients_idle;
	ipcbus_kchannel*events;
	ipcbus_kmethod*open,*close,*state,*mode,*watch,*request,*cancel,*rate;
	ipcbus_kproperty*state_property;
	/* Clockwise output rotation in degrees, watched for layout changes. */
	ipcbus_kproperty*rotation_property;
	ipcbus_kproperty*stats_property;
	frame_bus_property*properties;
	frame_present_method*present_methods;
};

static mutex frame_bus_lock=mutex_initiator("display-bus");
static frame_bus*frame_outputs;
static ipcbus_kmethod*frame_outputs_method;

static int frame_bus_uint(ipcbus_view args,const char*key,uint64_t*value){
	int64_t n;
	if(!ipcbus_view_int(ipcbus_view_get(args,key),&n))return EINVAL;
	if(n<0)return EINVAL;
	*value=(uint64_t)n;
	return 0;
}

static void frame_bus_number(ipcbus_writer*w,const char*key,uint64_t value){
	ipcbus_write_key(w,key);
	ipcbus_write_int(w,(int64_t)value);
}

static uint64_t frame_bus_time(uint64_t value){
	return MIN(value,(uint64_t)INT64_MAX);
}

static int frame_bus_reply(ipcbus_kcall*call,ipcbus_writer*w){
	const void*data;
	size_t length;
	int r=ipcbus_writer_finish(w,&data,&length);
	if(!r)r=ipcbus_kcall_reply(call,data,length);
	ipcbus_writer_fini(w);
	return r?-r:0;
}

static const char*frame_source_name(display_frame_source source){
	switch(source){
	case DISPLAY_FRAME_TE:return "te";
	case DISPLAY_FRAME_VBLANK:return "vblank";
	case DISPLAY_FRAME_SOFTWARE:return "software";
	default:return "none";
	}
}

static void frame_bus_timing(ipcbus_writer*w,const display_frame_state*state){
	uint64_t interval=0;
	(void)display_frame_interval_ns(state->rate_millihz,&interval);
	frame_bus_number(w,"generation",state->generation);
	frame_bus_number(w,"sequence",state->sequence);
	frame_bus_number(w,"event_seq",state->event_sequence);
	frame_bus_number(w,"timestamp_ns",frame_bus_time(state->timestamp_ns));
	frame_bus_number(w,"current_rate",state->rate_millihz);
	frame_bus_number(w,"target_rate",state->rate_millihz);
	frame_bus_number(w,"done_count",state->done_count);
	frame_bus_number(w,"done_ns",frame_bus_time(state->done_ns));
	frame_bus_number(w,"power_generation",state->power_generation);
	frame_bus_number(w,"interval_ns",interval);
	ipcbus_write_key(w,"source");
	ipcbus_write_string(w,frame_source_name(state->source));
	ipcbus_write_key(w,"clock");
	ipcbus_write_string(w,"monotonic_ns");
	ipcbus_write_key(w,"timing_valid");
	ipcbus_write_bool(w,state->source==DISPLAY_FRAME_TE||state->source==DISPLAY_FRAME_VBLANK);
	ipcbus_write_key(w,"connected");
	ipcbus_write_bool(w,state->connected);
	ipcbus_write_key(w,"power_on");
	ipcbus_write_bool(w,state->power_on);
	frame_bus_number(w,"error",state->error);
}

static int frame_bus_state_write(ipcbus_writer*w,
	const ipcbus_kread*read,void*private){
	frame_bus*output=private;
	(void)read;
	display_frame_state state;
	display_mode current;
	display_refresh_modes*modes;
	uint64_t rate_id=0;
	uint32_t requested_rate=0;
	const char*rate_status="idle";
	int rate_error=0;
	int r=display_frame_get(output->dev,&state);
	if(r)return r;
	(void)display_pipeline_rate_state(output->dev,&rate_id,&requested_rate,
		&rate_status,&rate_error);
	modes=malloc(sizeof(*modes));
	if(!modes)return ENOMEM;
	r=display_refresh_get(output->dev,modes);
	if(!r)r=display_mode_current(output->dev,NULL,&current);
	display_frame_state after;
	if(!r)r=display_frame_get(output->dev,&after);
	if(!r&&(state.generation!=after.generation||current.id!=state.mode_id||
		current.refresh_millihz!=state.rate_millihz))r=EAGAIN;
	if(r){free(modes);return r;}
	ipcbus_write_map_begin(w);
	frame_bus_timing(w,&state);
	frame_bus_number(w,"rate_id",rate_id);
	frame_bus_number(w,"requested_rate",requested_rate);
	ipcbus_write_key(w,"rate_status");
	ipcbus_write_string(w,rate_status);
	frame_bus_number(w,"rate_error",(uint64_t)(int64_t)rate_error);
	frame_bus_number(w,"current_mode",current.id);
	{
		uint32_t rotation=0;
		size_t width=0,height=0;
		(void)display_get_rotation(output->dev,&rotation);
		(void)display_get_logical_size(output->dev,&width,&height);
		frame_bus_number(w,"rotation",rotation);
		frame_bus_number(w,"logical_width",width);
		frame_bus_number(w,"logical_height",height);
	}
	frame_bus_number(w,"update_method",modes->update);
	frame_bus_number(w,"link_count",modes->link_count);
	ipcbus_write_key(w,"vrr_capable");
	ipcbus_write_bool(w,modes->vrr_capable);
	frame_bus_number(w,"vrr_min_millihz",modes->allowed_bounds.min_millihz);
	frame_bus_number(w,"vrr_max_millihz",modes->allowed_bounds.max_millihz);
	ipcbus_write_key(w,"capabilities");
	ipcbus_write_array_begin(w);
	for(size_t i=0;i<modes->capability_count;i++){
		display_refresh_capability*cap=&modes->capabilities[i];
		ipcbus_write_map_begin(w);
		frame_bus_number(w,"kind",cap->kind);
		frame_bus_number(w,"min_millihz",cap->bounds.min_millihz);
		frame_bus_number(w,"max_millihz",cap->bounds.max_millihz);
		ipcbus_write_key(w,"validated");
		ipcbus_write_bool(w,cap->validated);
		ipcbus_write_key(w,"transition_supported");
		ipcbus_write_bool(w,cap->transition_supported);
		ipcbus_write_key(w,"allowed");
		ipcbus_write_bool(w,cap->allowed);
		ipcbus_write_map_end(w);
	}
	ipcbus_write_array_end(w);
	ipcbus_write_key(w,"advertised_rates");
	ipcbus_write_array_begin(w);
	for(size_t i=0;i<modes->rate_count;i++)ipcbus_write_int(w,modes->rates[i]);
	ipcbus_write_array_end(w);
	ipcbus_write_key(w,"allowed_rates");
	ipcbus_write_array_begin(w);
	if(current.refresh_millihz)ipcbus_write_int(w,current.refresh_millihz);
	ipcbus_write_array_end(w);
	ipcbus_write_key(w,"modes");
	ipcbus_write_array_begin(w);
	for(size_t i=0;i<modes->count;i++){
		display_refresh_mode*mode=&modes->modes[i];
		ipcbus_write_map_begin(w);
		frame_bus_number(w,"id",mode->timing.id);
		frame_bus_number(w,"width",mode->timing.hdisplay);
		frame_bus_number(w,"height",mode->timing.vdisplay);
		frame_bus_number(w,"refresh_millihz",mode->refresh_millihz);
		frame_bus_number(w,"source",mode->source);
		frame_bus_number(w,"flags",mode->flags);
		ipcbus_write_map_end(w);
	}
	ipcbus_write_array_end(w);
	ipcbus_write_map_end(w);
	free(modes);
	return 0;
}

static int frame_bus_stats_write(ipcbus_writer*w,
	const ipcbus_kread*read,void*private){
	frame_bus*output=private;
	display_frame_stats stats;
	(void)read;
	int r=display_frame_stats_get(output->dev,&stats);
	if(r)return r;
	ipcbus_write_map_begin(w);
	frame_bus_number(w,"frames_total",stats.frames_total);
	frame_bus_number(w,"window_frames",stats.window_frames);
	frame_bus_number(w,"window_ms",stats.window_ns/1000000ULL);
	frame_bus_number(w,"fps_millihz",stats.fps_millihz);
	frame_bus_number(w,"fps_x10",(stats.fps_millihz+50U)/100U);
	frame_bus_number(w,"target_rate",stats.target_rate_millihz);
	frame_bus_number(w,"last_frame_us",stats.last_frame_ns/1000ULL);
	frame_bus_number(w,"avg_frame_us",stats.avg_frame_ns/1000ULL);
	frame_bus_number(w,"max_frame_us",stats.max_frame_ns/1000ULL);
	frame_bus_number(w,"jank_frames",stats.jank_frames);
	frame_bus_number(w,"timestamp_ns",frame_bus_time(stats.timestamp_ns));
	ipcbus_write_map_end(w);
	return 0;
}

static int frame_bus_property_read(ipcbus_writer*w,
	const ipcbus_kread*read,void*private){
	frame_bus_property*property=private;
	(void)read;
	ipcbus_writer snapshot;
	const void*data;
	size_t length;
	ipcbus_writer_init(&snapshot,NULL,0);
	int r=frame_bus_state_write(&snapshot,NULL,property->output);
	if(!r)r=ipcbus_writer_finish(&snapshot,&data,&length);
	if(!r)r=ipcbus_write_view(w,ipcbus_view_get(ipcbus_view_root(data,length,NULL),property->key));
	ipcbus_writer_fini(&snapshot);
	return r;
}

/* Encode the output's current rotation and publish it, creating the property on first use. */
static int frame_bus_rotation_publish(frame_bus*output){
	ipcbus_writer w;
	const void*data;
	size_t length;
	uint32_t rotation=0;
	int r;
	(void)display_get_rotation(output->dev,&rotation);
	ipcbus_writer_init(&w,NULL,0);
	ipcbus_write_int(&w,rotation);
	r=w.error?w.error:ipcbus_writer_finish(&w,&data,&length);
	if(!r)r=output->rotation_property?
		ipcbus_kproperty_set(output->rotation_property,data,length):
		ipcbus_kproperty_create(output->path,"Rotation",IPCBUS_PROP_READONLY,data,length,
			NULL,NULL,&output->rotation_property);
	ipcbus_writer_fini(&w);
	return r;
}

void display_frame_bus_rotation_changed(device*dev){
	mutex_lock_uninterruptible(&frame_bus_lock);
	for(frame_bus*output=frame_outputs;output;output=output->next)
		if(output->dev==dev){
			int r=frame_bus_rotation_publish(output);
			if(r)log_warn("display rotation property: %s",strerror(r));
			break;
		}
	mutex_unlock(&frame_bus_lock);
}

static int frame_bus_property_add(frame_bus*output,const char*name,const char*key){
	frame_bus_property*property=zalloc(sizeof(*property));
	if(!property)return ENOMEM;
	property->output=output,property->key=key;
	int r=ipcbus_kproperty_create_lazy(output->path,name,IPCBUS_PROP_READONLY,0444,
		NULL,frame_bus_property_read,property,&property->property);
	if(r){free(property);return r;}
	property->next=output->properties,output->properties=property;
	return 0;
}

static void frame_bus_notify(display_frame_listener*listener,display_frame_event event,
	const display_frame_state*state,uint64_t cookie){
	frame_bus_client*client=listener->private;
	ipcbus_writer w;
	const void*data;
	size_t length;
	const char*type;
	if(__atomic_load_n(&client->closing,__ATOMIC_ACQUIRE))return;
	assert(!cpu_get_current()->irq_frame&&!cpu_get_current()->atomic_depth);
	switch(event){
	case DISPLAY_FRAME_GRANT:type="Frame";break;
	case DISPLAY_FRAME_DONE:type="ConsumptionDone";break;
	case DISPLAY_FRAME_CHANGED:type="ModesChanged";break;
	case DISPLAY_FRAME_DISCONNECTED:type="Disconnected";break;
	default:type="TimingLost";break;
	}
	ipcbus_writer_init(&w,NULL,0);
	ipcbus_write_map_begin(&w);
	frame_bus_timing(&w,state);
	frame_bus_number(&w,"client",client->id);
	frame_bus_number(&w,"output_id",client->output->id);
	frame_bus_number(&w,"cookie",cookie);
	ipcbus_write_key(&w,"type");
	ipcbus_write_string(&w,type);
	uint64_t interval=0;
	(void)display_frame_interval_ns(state->rate_millihz,&interval);
	uint64_t target=state->timestamp_ns>INT64_MAX-interval?INT64_MAX:
		state->timestamp_ns+interval;
	frame_bus_number(&w,"target_ns",target);
	frame_bus_number(&w,"deadline_ns",target);
	ipcbus_write_map_end(&w);
	if(!ipcbus_writer_finish(&w,&data,&length))
		(void)ipcbus_kchannel_send_to(client->output->events,client->bus,data,length);
	ipcbus_writer_fini(&w);
}

static void frame_client_put(frame_bus_client*client){
	if(__atomic_sub_fetch(&client->refs,1,__ATOMIC_ACQ_REL))return;
	frame_bus*output=client->output;
	display_present_bus_close(client->presents);
	free(client);
	if(!__atomic_sub_fetch(&output->client_users,1,__ATOMIC_ACQ_REL))complete(&output->clients_idle);
}

static void frame_client_close(frame_bus_client*client){
	if(__atomic_exchange_n(&client->closing,true,__ATOMIC_ACQ_REL))return;
	frame_bus*output=client->output;
	mutex_lock_uninterruptible(&output->lock);
	for(frame_bus_client**at=&output->clients;*at;at=&(*at)->next)if(*at==client){
		*at=client->next;
		break;
	}
	mutex_unlock(&output->lock);
	display_frame_unlisten(&client->listener);
	if(client->rate_owner_epoch)
		display_pipeline_rate_abort_owner(output->dev,client->bus,
			client->rate_owner_epoch);
	ipcbus_kwatch_cancel(client->watch);
	frame_client_put(client);
}

static void frame_bus_gone(uint64_t bus,void*private){
	frame_bus_client*client=private;
	(void)bus;
	frame_client_close(client);
}

static frame_bus_client*frame_client_get(frame_bus*output,ipcbus_kcall*call){
	uint64_t id;
	frame_bus_client*found=NULL;
	if(frame_bus_uint(ipcbus_kcall_request(call),"client",&id))return NULL;
	mutex_lock_uninterruptible(&output->lock);
	for(frame_bus_client*c=output->clients;c;c=c->next)if(c->id==id&&
		c->bus==ipcbus_kcall_bus(call)&&!__atomic_load_n(&c->closing,__ATOMIC_ACQUIRE)){
		__atomic_add_fetch(&c->refs,1,__ATOMIC_RELAXED);
		found=c;
		break;
	}
	mutex_unlock(&output->lock);
	return found;
}

static int frame_bus_open(ipcbus_kcall*call,void*private){
	frame_bus*output=private;
	frame_bus_client*client;
	display_frame_state state;
	ipcbus_writer w;
	int r;
	if(!(client=zalloc(sizeof(*client))))return -ENOMEM;
	client->output=output,client->bus=ipcbus_kcall_bus(call),client->refs=2;
	client->listener.notify=frame_bus_notify,client->listener.private=client;
	mutex_lock_uninterruptible(&output->lock);
	r=display_frame_get(output->dev,&state);
	if(!r&&!output->next_client)r=EOVERFLOW;
	if(!r){
		client->id=output->next_client++;
		client->presents=display_present_bus_create(output->dev,client->bus,client->id,output->events);
		if(!client->presents)r=ENOMEM;
	}
	if(!r)r=display_frame_listen(output->dev,&client->listener);
	if(!r)r=ipcbus_kcall_watch_bus(call,frame_bus_gone,client,&client->watch);
	if(!r){
		client->next=output->clients,output->clients=client;
		if(!__atomic_fetch_add(&output->client_users,1,__ATOMIC_ACQ_REL))completion_reinit(&output->clients_idle);
	}
	mutex_unlock(&output->lock);
	if(r){
		display_present_bus_close(client->presents);
		display_frame_unlisten(&client->listener);
		free(client);
		return -r;
	}
	ipcbus_writer_init(&w,NULL,0);
	ipcbus_write_map_begin(&w);
	frame_bus_number(&w,"client",client->id);
	frame_bus_number(&w,"generation",state.generation);
	ipcbus_write_map_end(&w);
	frame_client_put(client);
	return frame_bus_reply(call,&w);
}

static int frame_bus_close(ipcbus_kcall*call,void*private){
	frame_bus_client*client=frame_client_get(private,call);
	if(!client)return -ENOENT;
	frame_client_close(client);
	frame_client_put(client);
	return 0;
}

static int frame_bus_state(ipcbus_kcall*call,void*private){
	frame_bus_client*client=frame_client_get(private,call);
	ipcbus_writer w;
	if(!client)return -ENOENT;
	ipcbus_writer_init(&w,NULL,0);
	int r=frame_bus_state_write(&w,NULL,private);
	frame_client_put(client);
	if(r){ipcbus_writer_fini(&w);return -r;}
	return frame_bus_reply(call,&w);
}

static int frame_bus_mode(ipcbus_kcall*call,void*private){
	frame_bus_client*client=frame_client_get(private,call);
	frame_bus*output=private;
	display_refresh_modes*modes;
	ipcbus_writer w;
	uint64_t id;
	int r;
	if(!client)return -ENOENT;
	modes=malloc(sizeof(*modes));
	if(!modes){frame_client_put(client);return -ENOMEM;}
	r=frame_bus_uint(ipcbus_kcall_request(call),"mode_id",&id);
	if(!r)r=display_refresh_get(output->dev,modes);
	ipcbus_writer_init(&w,NULL,0);
	if(!r){
		r=ENOENT;
		for(size_t i=0;i<modes->count;i++)if(modes->modes[i].timing.id==id){
			display_refresh_mode*mode=&modes->modes[i];
			display_timing*t=&mode->timing;
			ipcbus_write_map_begin(&w);
			frame_bus_number(&w,"id",t->id);
			frame_bus_number(&w,"pixel_clock_hz",mode->pixel_clock_hz);
			frame_bus_number(&w,"refresh_millihz",mode->refresh_millihz);
			frame_bus_number(&w,"source",mode->source);
			frame_bus_number(&w,"flags",mode->flags);
			frame_bus_number(&w,"hdisplay",t->hdisplay);
			frame_bus_number(&w,"hsync_start",t->hsync_start);
			frame_bus_number(&w,"hsync_end",t->hsync_end);
			frame_bus_number(&w,"htotal",t->htotal);
			frame_bus_number(&w,"vdisplay",t->vdisplay);
			frame_bus_number(&w,"vsync_start",t->vsync_start);
			frame_bus_number(&w,"vsync_end",t->vsync_end);
			frame_bus_number(&w,"vtotal",t->vtotal);
			frame_bus_number(&w,"transfer_us",mode->transfer_us);
			ipcbus_write_key(&w,"command");
			ipcbus_write_blob(&w,mode->command.data,mode->command.length);
			ipcbus_write_key(&w,"video_command");
			ipcbus_write_blob(&w,mode->video_command.data,mode->video_command.length);
			ipcbus_write_map_end(&w);
			r=0;
			break;
		}
	}
	frame_client_put(client);
	free(modes);
	if(r){ipcbus_writer_fini(&w);return -r;}
	return frame_bus_reply(call,&w);
}

static int frame_bus_request(ipcbus_kcall*call,void*private){
	frame_bus_client*client=frame_client_get(private,call);
	ipcbus_view args=ipcbus_kcall_request(call);
	uint64_t generation,cookie,earliest;
	int r;
	if(!client)return -ENOENT;
	r=frame_bus_uint(args,"generation",&generation);
	if(!r)r=frame_bus_uint(args,"cookie",&cookie);
	if(!r)r=frame_bus_uint(args,"earliest_ns",&earliest);
	if(!r&&!cookie)r=EINVAL;
	if(!r)r=display_frame_request(&client->listener,generation,cookie,earliest);
	frame_client_put(client);
	return r?-r:0;
}

static int frame_bus_cancel(ipcbus_kcall*call,void*private){
	frame_bus_client*client=frame_client_get(private,call);
	uint64_t cookie;
	int r;
	if(!client)return -ENOENT;
	r=frame_bus_uint(ipcbus_kcall_request(call),"cookie",&cookie);
	if(!r&&!cookie)r=EINVAL;
	if(!r)display_frame_cancel(&client->listener,cookie);
	frame_client_put(client);
	return r?-r:0;
}

static int frame_bus_rate(ipcbus_kcall*call,void*private){
	frame_bus*output=private;
	frame_bus_client*client=frame_client_get(output,call);
	ipcbus_view args=ipcbus_kcall_request(call);
	ipcbus_writer w;
	uint64_t generation,rate,id,accepted,owner_epoch=0;
	int r;
	if(!client)return -ENOENT;
	if(!window_display_manager_token(output->dev,client->bus,&owner_epoch))r=EPERM;
	else if((r=frame_bus_uint(args,"generation",&generation))==0&&
		(r=frame_bus_uint(args,"rate_millihz",&rate))==0&&rate>UINT32_MAX)r=EINVAL;
	if(!r)r=display_pipeline_request_rate(output->dev,client->bus,owner_epoch,
		generation,(uint32_t)rate,DISPLAY_RATE_BOUNDARY_TE,&id,&accepted);
	if(!r)client->rate_owner_epoch=owner_epoch;
	if(!r){
		ipcbus_writer_init(&w,NULL,0);
		ipcbus_write_map_begin(&w);
		frame_bus_number(&w,"rate_id",id);
		frame_bus_number(&w,"generation",accepted);
		ipcbus_write_map_end(&w);
	}
	frame_client_put(client);
	if(r)return -r;
	return frame_bus_reply(call,&w);
}

static int frame_bus_outputs(ipcbus_kcall*call,void*private){
	ipcbus_writer w;
	(void)private;
	ipcbus_writer_init(&w,NULL,0);
	ipcbus_write_array_begin(&w);
	mutex_lock_uninterruptible(&frame_bus_lock);
	for(frame_bus*output=frame_outputs;output;output=output->next){
		ipcbus_write_map_begin(&w);
		frame_bus_number(&w,"id",output->id);
		ipcbus_write_key(&w,"path");
		ipcbus_write_string(&w,output->path);
		/* The device name keys per-output settings such as /display/rotation/<device>. */
		ipcbus_write_key(&w,"device");
		ipcbus_write_string(&w,output->dev->id);
		ipcbus_write_map_end(&w);
	}
	mutex_unlock(&frame_bus_lock);
	ipcbus_write_array_end(&w);
	return frame_bus_reply(call,&w);
}

static int frame_present_call(ipcbus_kcall*call,void*private){
	frame_present_method*method=private;
	frame_bus_client*client=frame_client_get(method->output,call);
	if(!client)return -ENOENT;
	int r=display_present_bus_call(client->presents,method->name,call);
	frame_client_put(client);
	return r;
}

static int frame_present_add(frame_bus*output,const char*name){
	frame_present_method*method=zalloc(sizeof(*method));
	if(!method)return ENOMEM;
	method->output=output,method->name=name;
	int r=ipcbus_kmethod_create_group(output->path,name,0,IPCBUS_GROUP_VIDEO,0770,frame_present_call,method,&method->method);
	if(r){free(method);return r;}
	method->next=output->present_methods,output->present_methods=method;
	return 0;
}

static void frame_bus_release(frame_bus*output){
	while(output->present_methods){
		frame_present_method*method=output->present_methods;
		output->present_methods=method->next;
		ipcbus_kmethod_destroy(method->method);
		free(method);
	}
	ipcbus_kmethod_destroy(output->open);
	ipcbus_kmethod_destroy(output->close);
	ipcbus_kmethod_destroy(output->state);
	ipcbus_kmethod_destroy(output->mode);
	ipcbus_kmethod_destroy(output->watch);
	ipcbus_kmethod_destroy(output->request);
	ipcbus_kmethod_destroy(output->cancel);
	ipcbus_kmethod_destroy(output->rate);
	ipcbus_kproperty_destroy(output->state_property);
	ipcbus_kproperty_destroy(output->rotation_property);
	ipcbus_kproperty_destroy(output->stats_property);
	while(output->properties){
		frame_bus_property*property=output->properties;
		output->properties=property->next;
		ipcbus_kproperty_destroy(property->property);
		free(property);
	}
	for(;;){
		mutex_lock_uninterruptible(&output->lock);
		frame_bus_client*client=output->clients;
		if(client)__atomic_add_fetch(&client->refs,1,__ATOMIC_RELAXED);
		mutex_unlock(&output->lock);
		if(!client)break;
		frame_client_close(client);
		frame_client_put(client);
	}
	while(__atomic_load_n(&output->client_users,__ATOMIC_ACQUIRE))
		wait_for_completion(&output->clients_idle);
	ipcbus_kchannel_destroy(output->events);
	free(output);
}

static int frame_bus_add(device*dev){
	display_device*display=display_from_device(dev);
	display_record record;
	frame_bus*output;
	int r;
	if(!display||!display->endpoint)return ENODEV;
	CHKRET(display_endpoint_record_get(display->endpoint,&record));
	if(!(output=zalloc(sizeof(*output))))return ENOMEM;
	output->dev=dev,output->id=record.id,output->next_client=1;
	mutex_init(&output->lock,"display-bus-output");
	completion_init(&output->clients_idle,"display-bus-clients");
	snprintf(output->path,sizeof(output->path),"/kernel/display/output%llu",(unsigned long long)output->id);
	r=ipcbus_kchannel_create(output->path,"events",&output->events);
#define METHOD(_field,_name,_fn) do{if(!r)r=ipcbus_kmethod_create_group( \
	output->path,_name,0,IPCBUS_GROUP_VIDEO,0770,_fn,output,&output->_field);}while(0)
	METHOD(open,"Open",frame_bus_open);
	METHOD(close,"Close",frame_bus_close);
	METHOD(state,"GetState",frame_bus_state);
	METHOD(mode,"GetMode",frame_bus_mode);
	METHOD(watch,"Watch",frame_bus_state);
	METHOD(request,"RequestFrame",frame_bus_request);
	METHOD(cancel,"CancelFrame",frame_bus_cancel);
	if(!r)r=ipcbus_kmethod_create_group(output->path,"RequestRate",0,0,0700,
		frame_bus_rate,output,&output->rate);
#undef METHOD
#define PRESENT(_name) do{if(!r)r=frame_present_add(output,_name);}while(0)
	PRESENT("ImportBuffer");
	PRESENT("FenceFromGfx2d");
	PRESENT("PresentBuffer");
	PRESENT("GetFence");
	PRESENT("WaitFence");
	PRESENT("GetPresent");
	PRESENT("ReleaseFence");
	PRESENT("ReleasePresent");
	PRESENT("ReleaseBuffer");
#undef PRESENT
	if(!r)r=ipcbus_kproperty_create_lazy(output->path,"State",IPCBUS_PROP_READONLY,0444,
		NULL,frame_bus_state_write,output,&output->state_property);
	if(!r)r=frame_bus_rotation_publish(output);
	if(!r)r=ipcbus_kproperty_create_lazy(output->path,"FrameStats",IPCBUS_PROP_READONLY,0444,
		NULL,frame_bus_stats_write,output,&output->stats_property);
#define PROPERTY(_name,_key) do{if(!r)r=frame_bus_property_add(output,_name,_key);}while(0)
	PROPERTY("Generation","generation");
	PROPERTY("CurrentMode","current_mode");
	PROPERTY("LogicalWidth","logical_width");
	PROPERTY("LogicalHeight","logical_height");
	PROPERTY("CurrentRate","current_rate");
	PROPERTY("TargetRate","target_rate");
	PROPERTY("Modes","modes");
	PROPERTY("AllowedRates","allowed_rates");
	PROPERTY("Source","source");
	PROPERTY("Clock","clock");
	PROPERTY("TimingValid","timing_valid");
	PROPERTY("Capabilities","capabilities");
	PROPERTY("VrrCapable","vrr_capable");
	PROPERTY("VrrMinRate","vrr_min_millihz");
	PROPERTY("VrrMaxRate","vrr_max_millihz");
	PROPERTY("Power","power_on");
#undef PROPERTY
	if(r){frame_bus_release(output);return r;}
	mutex_lock_uninterruptible(&frame_bus_lock);
	output->next=frame_outputs,frame_outputs=output;
	mutex_unlock(&frame_bus_lock);
	return 0;
}

void display_frame_bus_remove(device*dev){
	frame_bus*output=NULL;
	mutex_lock_uninterruptible(&frame_bus_lock);
	for(frame_bus**at=&frame_outputs;*at;at=&(*at)->next)if((*at)->dev==dev){
		output=*at,*at=output->next;
		break;
	}
	mutex_unlock(&frame_bus_lock);
	if(output)frame_bus_release(output);
}

static display_client frame_bus_client_driver={.added=frame_bus_add};

static void frame_bus_init(void){
	int r=ipcbus_kmethod_create_group("/kernel/display","Outputs",0,0,0555,frame_bus_outputs,NULL,&frame_outputs_method);
	if(!r)r=display_client_register(&frame_bus_client_driver);
	if(r)log_warn("display events registration: %s",strerror(r));
}

KERNEL_CONSTRUCTOR(frame_bus_init);
