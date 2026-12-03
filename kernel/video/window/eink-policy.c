/* SPDX-License-Identifier: LGPL-3.0-or-later */

#include<defines.h>
#include<errno.h>
#include<stdbool.h>
#include<stdint.h>
#include<kernel/interaction/display/display.h>
#include<kernel/interaction/display/display-frame.h>
#include<kernel/video/window-present.h>
#include"device-private.h"

void window_eink_unregister(window_device*windowdev);

static void window_eink_map_begin(ipcbus_writer*w){
	ipcbus_write_map_begin(w);
}

static void window_eink_map_end(ipcbus_writer*w){
	ipcbus_write_map_end(w);
}

static void window_eink_number(ipcbus_writer*w,const char*key,int64_t value){
	ipcbus_write_key(w,key),ipcbus_write_int(w,value);
}

static int window_eink_property_read_id(
	ipcbus_writer*w,const ipcbus_kread*read,void*priv,unsigned id
){
	window_device*windowdev=priv;
	(void)read;
	if(!windowdev)return ENODEV;
	window_eink_map_begin(w);
	switch(id){
	case 1:
		ipcbus_write_key(w,"eink"),ipcbus_write_bool(w,windowdev->eink_capable);
		window_eink_number(w,"refreshMinHz",windowdev->eink_capable?1:1);
		window_eink_number(w,"refreshMaxHz",windowdev->eink_refresh_hz);
		window_eink_number(w,"updateMs",windowdev->eink_update_ms);
		window_eink_number(w,"partialLimit",windowdev->eink_partial_limit);
		ipcbus_write_key(w,"waveforms"),ipcbus_write_array_begin(w);
		ipcbus_write_array_end(w);
		ipcbus_write_key(w,"powerProfiles"),ipcbus_write_array_begin(w);
		ipcbus_write_array_end(w);
		break;
	case 2:
		ipcbus_write_key(w,"enabled"),ipcbus_write_bool(w,windowdev->eink_capable);
		window_eink_number(w,"refreshHz",windowdev->eink_refresh_hz);
		window_eink_number(w,"updateMs",windowdev->eink_update_ms);
		window_eink_number(w,"partialLimit",windowdev->eink_partial_limit);
		window_eink_number(w,"partialCount",windowdev->eink_partial_count);
		ipcbus_write_key(w,"pending"),ipcbus_write_bool(w,windowdev->eink_pending);
		window_eink_number(w,"generation",windowdev->eink_generation);
		break;
	case 3:
		ipcbus_write_key(w,"supported"),ipcbus_write_bool(w,false);
		window_eink_number(w,"selected",windowdev->eink_waveform);
		window_eink_number(w,"fullRefreshDue",windowdev->eink_partial_count>=windowdev->eink_partial_limit);
		break;
	case 4:
		ipcbus_write_key(w,"supported"),ipcbus_write_bool(w,false);
		window_eink_number(w,"requested",windowdev->eink_power_profile);
		window_eink_number(w,"effective",windowdev->eink_power_profile);
		window_eink_number(w,"revision",1);
		break;
	case 5:
		ipcbus_write_key(w,"supported"),ipcbus_write_bool(w,windowdev->eink_temperature_supported);
		if(windowdev->eink_temperature_supported)
			window_eink_number(w,"millidegrees",windowdev->eink_temperature_millidegrees);
		window_eink_number(w,"revision",1);
		break;
	default:window_eink_map_end(w);return EINVAL;
	}
	window_eink_map_end(w);
	return 0;
}

#define EINK_PROPERTY_READER(_name,_id) \
static int _name(ipcbus_writer*w,const ipcbus_kread*read,void*priv){ \
	return window_eink_property_read_id(w,read,priv,_id); \
}
EINK_PROPERTY_READER(window_eink_capabilities_read,1)
EINK_PROPERTY_READER(window_eink_state_read,2)
EINK_PROPERTY_READER(window_eink_waveform_read,3)
EINK_PROPERTY_READER(window_eink_power_read,4)
EINK_PROPERTY_READER(window_eink_temperature_read,5)

int window_eink_register(window_device*windowdev){
	static const struct{const char*name;unsigned id;ipcbus_kproperty_read_fn read;}props[]={
		{"Capabilities",1,window_eink_capabilities_read},
		{"Eink",2,window_eink_state_read},
		{"Waveform",3,window_eink_waveform_read},
		{"Power",4,window_eink_power_read},
		{"Temperature",5,window_eink_temperature_read},
	};
	int r;
	if(!windowdev)return EINVAL;
	for(size_t i=0;i<ARRAY_SIZE(props);i++){
		ipcbus_kproperty**slot;
		switch(props[i].id){
		case 1:slot=&windowdev->capabilities;break;
		case 2:slot=&windowdev->eink;break;
		case 3:slot=&windowdev->waveform;break;
		case 4:slot=&windowdev->power;break;
		default:slot=&windowdev->temperature;break;
		}
		r=ipcbus_kproperty_create_lazy(windowdev->path,props[i].name,
			IPCBUS_PROP_READONLY,0444,NULL,props[i].read,windowdev,slot);
		if(r){window_eink_unregister(windowdev);return r;}
	}
	return 0;
}

void window_eink_unregister(window_device*windowdev){
	uint64_t cookie=0,generation=0;
	if(!windowdev)return;
	mutex_lock_uninterruptible(&windowdev->eink_lock);
	if(windowdev->eink_pending){
		cookie=windowdev->eink_pending_cookie;
		generation=windowdev->eink_pending_generation;
		windowdev->eink_pending=false;
		windowdev->eink_pending_full=false;
		windowdev->eink_pending_frame=0;
		windowdev->eink_pending_cookie=0;
		windowdev->eink_pending_bus=0;
		windowdev->eink_pending_client_id=0;
		windowdev->eink_pending_generation=0;
	}
	mutex_unlock(&windowdev->eink_lock);
	if(generation)display_commit_cancel(windowdev->display,cookie,generation);
	if(windowdev->temperature)ipcbus_kproperty_destroy(windowdev->temperature),windowdev->temperature=NULL;
	if(windowdev->power)ipcbus_kproperty_destroy(windowdev->power),windowdev->power=NULL;
	if(windowdev->waveform)ipcbus_kproperty_destroy(windowdev->waveform),windowdev->waveform=NULL;
	if(windowdev->eink)ipcbus_kproperty_destroy(windowdev->eink),windowdev->eink=NULL;
	if(windowdev->capabilities)ipcbus_kproperty_destroy(windowdev->capabilities),windowdev->capabilities=NULL;
}

static uint64_t window_eink_now_ms(void){return display_frame_now_ns()/UINT64_C(1000000);}

int window_eink_present_begin(window_device*windowdev,bool*full,uint64_t cookie,uint64_t bus,uint32_t client_id,uint64_t frame,uint64_t*generation){
	uint64_t now,period;
	int r=0;
	if(!windowdev||!full||!windowdev->eink_capable)return 0;
	mutex_lock_uninterruptible(&windowdev->eink_lock);
	now=window_eink_now_ms();
	period=(1000U+windowdev->eink_refresh_hz-1U)/windowdev->eink_refresh_hz;
	if(windowdev->eink_pending)r=EBUSY;
	else{
		if(!*full&&windowdev->eink_partial_count>=windowdev->eink_partial_limit)*full=true;
		if(windowdev->eink_last_complete_ms&&
			(now<windowdev->eink_last_complete_ms||now-windowdev->eink_last_complete_ms<period))
			r=EAGAIN;
	}
	if(!r){
		windowdev->eink_pending=true;
		windowdev->eink_pending_full=*full;
		windowdev->eink_pending_cookie=cookie;
		windowdev->eink_pending_bus=bus;
		windowdev->eink_pending_client_id=client_id;
		windowdev->eink_pending_frame=frame;
		windowdev->eink_pending_generation=++windowdev->eink_generation;
		if(generation)*generation=windowdev->eink_pending_generation;
	}
	mutex_unlock(&windowdev->eink_lock);
	return r;
}

void window_eink_present_abort(
	window_device*windowdev,uint64_t cookie,uint64_t generation
){
	if(!windowdev||!windowdev->eink_capable)return;
	mutex_lock_uninterruptible(&windowdev->eink_lock);
	if(!windowdev->eink_pending||
		windowdev->eink_pending_cookie!=cookie||
		windowdev->eink_pending_generation!=generation){
		mutex_unlock(&windowdev->eink_lock);
		return;
	}
	windowdev->eink_pending=false;
	windowdev->eink_pending_full=false;
	windowdev->eink_pending_frame=0;
	windowdev->eink_pending_cookie=0;
	windowdev->eink_pending_bus=0;
	windowdev->eink_pending_client_id=0;
	windowdev->eink_pending_generation=0;
	mutex_unlock(&windowdev->eink_lock);
	if(generation)display_commit_cancel(windowdev->display,cookie,generation);
}

void window_eink_present_submitted(
	window_device*windowdev,uint64_t cookie,uint64_t generation,uint64_t frame
){
	if(!windowdev||!windowdev->eink_capable)return;
	mutex_lock_uninterruptible(&windowdev->eink_lock);
	if(windowdev->eink_pending&&windowdev->eink_pending_cookie==cookie&&
		windowdev->eink_pending_generation==generation)
		windowdev->eink_pending_frame=frame;
	mutex_unlock(&windowdev->eink_lock);
}

bool window_eink_commit_done(
	window_device*windowdev,struct window_event*event,
	uint64_t cookie,uint64_t generation,int status
){
	bool accepted=false;
	if(!windowdev||!event||!windowdev->eink_capable)return false;
	mutex_lock_uninterruptible(&windowdev->eink_lock);
	if(windowdev->eink_pending&&windowdev->eink_pending_generation==generation&&
		windowdev->eink_pending_cookie==cookie){
		accepted=true;
		event->serial=windowdev->eink_pending_generation;
		event->cookie=windowdev->eink_pending_cookie;
		event->frame=windowdev->eink_pending_frame;
		if(status){
			event->flags|=WINDOW_EVENT_COMMIT_FAILED;
			windowdev->eink_pending=false;
		}else{
			windowdev->eink_pending=false;
		windowdev->eink_last_complete_ms=window_eink_now_ms();
		if(windowdev->eink_pending_full)windowdev->eink_partial_count=0;
		else windowdev->eink_partial_count++;
		if(windowdev->eink_pending_full)event->flags|=WINDOW_EVENT_COMMIT_FULL;
		}
	}
	if(accepted){
		windowdev->eink_pending_full=false;
		windowdev->eink_pending_frame=0;
		windowdev->eink_pending_cookie=0;
		windowdev->eink_pending_bus=0;
		windowdev->eink_pending_client_id=0;
		windowdev->eink_pending_generation=0;
	}
	mutex_unlock(&windowdev->eink_lock);
	return accepted;
}

void window_eink_cancel_client(window_device*windowdev,window_client*client){
	uint64_t cookie=0,generation=0;
	if(!windowdev||!client||!windowdev->eink_capable)return;
	mutex_lock_uninterruptible(&windowdev->eink_lock);
	if(windowdev->eink_pending&&windowdev->eink_pending_bus==client->bus&&
		windowdev->eink_pending_client_id==client->id){
		cookie=windowdev->eink_pending_cookie;
		generation=windowdev->eink_pending_generation;
		windowdev->eink_pending=false;
		windowdev->eink_pending_full=false;
		windowdev->eink_pending_frame=0;
		windowdev->eink_pending_cookie=0;
		windowdev->eink_pending_bus=0;
		windowdev->eink_pending_client_id=0;
		windowdev->eink_pending_generation=0;
	}
	mutex_unlock(&windowdev->eink_lock);
	if(generation)display_commit_cancel(windowdev->display,cookie,generation);
}

static int window_eink_owner(window_request*request){
	window_device*windowdev;
	window_client*client;
	uintn_t flags;
	bool owner;
	if(!request||!(windowdev=request->device)||(client=request->client)==NULL)
		return EACCES;
	flags=spinlock_lock_irqsave(&windowdev->clients_lock);
	owner=windowdev->manager==client&&client->manager&&client->listed&&
		!client->closing&&!client->closed;
	spinlock_unlock_irqrestore(&windowdev->clients_lock,flags);
	return owner?0:EACCES;
}

int window_method_select_waveform(window_request*request){
	uint64_t waveform;
	int r=window_eink_owner(request);
	if(r)return r;
	if(!request->device->eink_capable)return EOPNOTSUPP;
	if((r=window_arg_require(window_arg_uint(request,"waveform",2,(uint64_t*)&waveform))))return r;
	(void)waveform;
	/* The provider has no waveform control contract yet; never accept a no-op. */
	return EOPNOTSUPP;
}

int window_method_set_power_profile(window_request*request){
	uint64_t profile;
	int r=window_eink_owner(request);
	if(r)return r;
	if(!request->device->eink_capable)return EOPNOTSUPP;
	if((r=window_arg_require(window_arg_uint(request,"profile",2,(uint64_t*)&profile))))return r;
	(void)profile;
	/* The provider has no power-profile contract yet; never accept a no-op. */
	return EOPNOTSUPP;
}
