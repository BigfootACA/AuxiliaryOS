// SPDX-License-Identifier: GPL-2.0-or-later
/* Framebuffer objects and exclusive scanout sessions on ipcbus. */

#define TAG "fb-ipcbus"
#include<defines.h>
#include<errno.h>
#include<limits.h>
#include<stdint.h>
#include<stdio.h>
#include<stdlib.h>
#include<string.h>
#include<kernel/core/initdata.h>
#include<kernel/core/log.h>
#include<kernel/core/spinlock.h>
#include<kernel/core/atomic.h>
#include<kernel/ipc/ipcbus.h>
#include<kernel/ipc/ipcbus-collection.h>
#include<kernel/ipc/kobject-bus.h>
#include<kernel/task/task.h>
#include<kernel/task/sync.h>
#include<kernel/task/wait-event.h>
#include<kernel/task/workqueue.h>
#include<kernel/interaction/display/display-frame.h>
#include "fbdev.h"
#include<kernel/video/kiosk-guard.h>

#define FB_BUS_PATH "/kernel/display/framebuffer"
#define FB_SESSION_NAME "session"
#define FB_EVENT_CAPACITY 32U
#define FB_PIXEL_MAX 65536U
#define FB_VBLANK_MAX_MS 60000U
#define FB_PATH_MAX 256U

typedef enum fb_session_event_type{
	FB_EVENT_VBLANK,FB_EVENT_HOTPLUG,
}fb_session_event_type;

typedef struct fb_session_event{
	uint64_t sequence,monotonic_ns;
	uint32_t refresh_millihz;
	fb_session_event_type type;
	bool connected;
}fb_session_event;

struct fb_ipcbus_object{
	fbdev*fb;
	struct fb_session*sessions;
	spinlock lock;
	spinlock ref_lock;
	wait_queue refs_wait;
	unsigned refs;
	uint64_t instance;
	char path[192];
	char device_path[256];
	ipcbus_kproperty*device;
	ipcbus_kproperty*instance_prop;
	ipcbus_kproperty*info;
	ipcbus_kproperty*mode;
	ipcbus_kproperty*state;
	ipcbus_kproperty*capabilities;
	ipcbus_kmethod*acquire;
	bool removed;
};

struct fb_session{
	struct fb_ipcbus_object*object;
	struct fb_session*next;
	ipcbus_kwatch*watch;
	ipcbus_kchannel*events;
	ipcbus_kproperty*owner_bus_prop;
	ipcbus_kproperty*state;
	ipcbus_kproperty*capabilities;
	ipcbus_kmethod*set_mode;
	ipcbus_kmethod*pan;
	ipcbus_kmethod*blank;
	ipcbus_kmethod*read_pixels;
	ipcbus_kmethod*write_pixels;
	ipcbus_kmethod*map;
	ipcbus_kmethod*wait_vblank;
	ipcbus_kmethod*close;
	display_frame_listener listener;
	wait_queue vblank_wait;
	work_struct wake_work;
	work_struct destroy_work;
	fb_session_event queue[FB_EVENT_CAPACITY];
	char path[FB_PATH_MAX];
	uint64_t instance;
	uint64_t owner_bus;
	uint64_t sequence;
	uint64_t vblank_sequence;
	uint64_t vblank_ns;
	uint64_t wait_target;
	unsigned head,tail;
	uint64_t dropped;
	bool closed;
	bool stopping;
	bool wake_pending;
	bool destroy_queued;
};

static spinlock fb_pointer_lock=spinlock_initiator;
static mutex fb_root_lock=mutex_initiator("fb-ipcbus-root");
static ipcbus_collection fb_root;
static uint64_t next_instance,next_session;
static bool fb_root_ready;

static int fb_root_prepare(void){
	int r=0;
	mutex_lock_uninterruptible(&fb_root_lock);
	if(!fb_root_ready){
		if(!(r=ipcbus_collection_init(&fb_root,FB_BUS_PATH)))
			fb_root_ready=true;
	}
	mutex_unlock(&fb_root_lock);
	return r;
}

static void fb_object_get(struct fb_ipcbus_object*object){
	spinlock_lock(&object->ref_lock);
	object->refs++;
	spinlock_unlock(&object->ref_lock);
}

static void fb_object_put(struct fb_ipcbus_object*object){
	bool wake=false,free_object=false;
	spinlock_lock(&object->ref_lock);
	if(!--object->refs)free_object=true;
	else if(object->removed&&object->refs==1)wake=true;
	spinlock_unlock(&object->ref_lock);
	if(wake)wait_queue_wake_all(&object->refs_wait);
	if(free_object)free(object);
}

static void fb_object_wait_sessions(struct fb_ipcbus_object*object){
	spinlock_lock(&object->ref_lock);
	while(object->refs>1)
		(void)wait_queue_wait_guarded_uninterruptible(&object->refs_wait,
			&object->ref_lock);
	spinlock_unlock(&object->ref_lock);
}

static const char*fb_format_name(color_format format){
	switch(format){
	case FORMAT_RGB565:return "rgb565";
	case FORMAT_BGR565:return "bgr565";
	case FORMAT_RGBA5551:return "rgba5551";
	case FORMAT_BGRA5551:return "bgra5551";
	case FORMAT_ARGB1555:return "argb1555";
	case FORMAT_ABGR1555:return "abgr1555";
	case FORMAT_RGBA5658:return "rgba5658";
	case FORMAT_BGRA5658:return "bgra5658";
	case FORMAT_ARGB8565:return "argb8565";
	case FORMAT_ABGR8565:return "abgr8565";
	case FORMAT_RGB888:return "rgb888";
	case FORMAT_BGR888:return "bgr888";
	case FORMAT_ARGB8888:return "argb8888";
	case FORMAT_ABGR8888:return "abgr8888";
	case FORMAT_BGRA8888:return "bgra8888";
	case FORMAT_RGBA8888:return "rgba8888";
	case FORMAT_ARGB2101010:return "argb2101010";
	case FORMAT_ABGR2101010:return "abgr2101010";
	case FORMAT_RGBA1010102:return "rgba1010102";
	case FORMAT_BGRA1010102:return "bgra1010102";
	default:return "unknown";
	}
}

static int fb_write_info(ipcbus_writer*w,fbdev*fb){
	fbdev_info info;
	int r;
	if((r=fbdev_info_get(fb,&info)))return r;
	ipcbus_write_map_begin(w);
	ipcbus_write_key(w,"width");ipcbus_write_int(w,info.width);
	ipcbus_write_key(w,"height");ipcbus_write_int(w,info.height);
	ipcbus_write_key(w,"stride_bytes");ipcbus_write_int(w,info.stride);
	ipcbus_write_key(w,"format");
	ipcbus_write_string(w,fb_format_name(info.format));
	ipcbus_write_key(w,"bits_per_pixel");
	ipcbus_write_int(w,info.bits_per_pixel);
	ipcbus_write_key(w,"size_bytes");ipcbus_write_int(w,info.size);
	ipcbus_write_map_end(w);
	return w->error;
}

static int fb_write_mode(ipcbus_writer*w,fbdev*fb){
	display_mode mode;
	int r;
	if((r=display_mode_current(fb->display,NULL,&mode)))return r;
	ipcbus_write_map_begin(w);
	ipcbus_write_key(w,"width");ipcbus_write_int(w,mode.width);
	ipcbus_write_key(w,"height");ipcbus_write_int(w,mode.height);
	ipcbus_write_key(w,"virtual_width");ipcbus_write_int(w,mode.width);
	ipcbus_write_key(w,"virtual_height");ipcbus_write_int(w,mode.height);
	ipcbus_write_key(w,"xoffset");ipcbus_write_int(w,0);
	ipcbus_write_key(w,"yoffset");ipcbus_write_int(w,0);
	ipcbus_write_key(w,"refresh_millihz");
	ipcbus_write_int(w,mode.refresh_millihz);
	ipcbus_write_map_end(w);
	return w->error;
}

static int fb_write_state(ipcbus_writer*w,fbdev*fb){
	const void*owner=NULL;
	char name[64]={0};
	fbdev_info info;
	int r;
	if((r=fbdev_info_get(fb,&info)))return r;
	if((r=display_scanout_get(fb->display,&owner,name,sizeof(name))))return r;
	(void)owner;
	ipcbus_write_map_begin(w);
	ipcbus_write_key(w,"blanked");ipcbus_write_bool(w,info.blanked);
	ipcbus_write_key(w,"owner");
	if(name[0])ipcbus_write_string(w,name);
	else ipcbus_write_null(w);
	ipcbus_write_key(w,"backend");ipcbus_write_string(w,"fbdev");
	ipcbus_write_map_end(w);
	return w->error;
}

static int fb_object_instance_read(ipcbus_writer*w,const ipcbus_kread*read,
	void*priv){
	struct fb_ipcbus_object*object=priv;
	(void)read;
	return ipcbus_write_int(w,object->instance);
}

static int fb_property_string_read(ipcbus_writer*w,const ipcbus_kread*read,
	void*priv){
	(void)read;
	return ipcbus_write_string(w,priv);
}

static int fb_object_info_read(ipcbus_writer*w,const ipcbus_kread*read,
	void*priv){
	struct fb_ipcbus_object*object=priv;
	(void)read;
	return fb_write_info(w,object->fb);
}

static int fb_object_mode_read(ipcbus_writer*w,const ipcbus_kread*read,
	void*priv){
	struct fb_ipcbus_object*object=priv;
	(void)read;
	return fb_write_mode(w,object->fb);
}

static int fb_object_state_read(ipcbus_writer*w,const ipcbus_kread*read,
	void*priv){
	struct fb_ipcbus_object*object=priv;
	(void)read;
	return fb_write_state(w,object->fb);
}

static int fb_object_capabilities_read(ipcbus_writer*w,
	const ipcbus_kread*read,void*priv){
	struct fb_ipcbus_object*object=priv;
	display_frame_state state;
	(void)read;
	ipcbus_write_map_begin(w);
	ipcbus_write_key(w,"exclusive_backend");ipcbus_write_bool(w,true);
	ipcbus_write_key(w,"blank");ipcbus_write_bool(w,true);
	ipcbus_write_key(w,"pan");ipcbus_write_bool(w,false);
	ipcbus_write_key(w,"mmap");ipcbus_write_bool(w,false);
	ipcbus_write_key(w,"vblank");
	ipcbus_write_bool(w,!display_frame_get(object->fb->display,&state)&&
		state.connected);
	ipcbus_write_key(w,"max_read_bytes");ipcbus_write_int(w,FB_PIXEL_MAX);
	ipcbus_write_key(w,"max_write_bytes");ipcbus_write_int(w,FB_PIXEL_MAX);
	ipcbus_write_map_end(w);
	return w->error;
}

static int fb_session_enter(struct fb_session*session,ipcbus_kcall*call,
	fbdev**out){
	struct fb_ipcbus_object*object=session->object;
	int r=0;
	if((r=kiosk_guard_display_check(session))!=0)return r;
	spinlock_lock(&object->lock);
	if(ipcbus_kcall_bus(call)!=session->owner_bus)r=EACCES;
	else if(session->closed)r=ESTALE;
	else if(object->removed||!object->fb)r=ENODEV;
	else *out=object->fb;
	spinlock_unlock(&object->lock);
	return r;
}

static bool fb_session_active(struct fb_session*session){
	return !__atomic_load_n(&session->closed,__ATOMIC_ACQUIRE);
}

static int fb_session_state_read(ipcbus_writer*w,const ipcbus_kread*read,
	void*priv){
	struct fb_session*session=priv;
	struct fb_ipcbus_object*object=session->object;
	unsigned queued=0;
	(void)read;
	spinlock_lock(&object->lock);
	for(unsigned at=session->tail;at!=session->head;
	    at=(at+1U)%FB_EVENT_CAPACITY)queued++;
	ipcbus_write_map_begin(w);
	ipcbus_write_key(w,"active");
	ipcbus_write_bool(w,!session->closed&&!object->removed);
	ipcbus_write_key(w,"queued_events");ipcbus_write_int(w,queued);
	ipcbus_write_key(w,"dropped_events");ipcbus_write_int(w,session->dropped);
	ipcbus_write_key(w,"sequence");ipcbus_write_int(w,session->sequence);
	ipcbus_write_key(w,"vblank_sequence");
	ipcbus_write_int(w,session->vblank_sequence);
	ipcbus_write_key(w,"vblank_monotonic_ns");
	ipcbus_write_int(w,session->vblank_ns);
	ipcbus_write_map_end(w);
	spinlock_unlock(&object->lock);
	return w->error;
}

static int fb_session_capabilities_read(ipcbus_writer*w,
	const ipcbus_kread*read,void*priv){
	struct fb_session*session=priv;
	display_frame_state state;
	(void)read;
	ipcbus_write_map_begin(w);
	ipcbus_write_key(w,"set_mode");ipcbus_write_bool(w,true);
	ipcbus_write_key(w,"pan");ipcbus_write_bool(w,false);
	ipcbus_write_key(w,"blank");ipcbus_write_bool(w,true);
	ipcbus_write_key(w,"read_pixels");ipcbus_write_bool(w,true);
	ipcbus_write_key(w,"write_pixels");ipcbus_write_bool(w,true);
	ipcbus_write_key(w,"mmap");ipcbus_write_bool(w,false);
	ipcbus_write_key(w,"vblank");
	ipcbus_write_bool(w,!display_frame_get(session->object->fb->display,
		&state)&&state.connected);
	ipcbus_write_key(w,"max_read_bytes");ipcbus_write_int(w,FB_PIXEL_MAX);
	ipcbus_write_key(w,"max_write_bytes");ipcbus_write_int(w,FB_PIXEL_MAX);
	ipcbus_write_map_end(w);
	return w->error;
}

static int fb_mode_check(const display_mode*current,ipcbus_view mode){
	int64_t width,height,virtual_width,virtual_height,xoffset,yoffset;
	if(!ipcbus_view_int(ipcbus_view_get(mode,"width"),&width)||
	   !ipcbus_view_int(ipcbus_view_get(mode,"height"),&height)||
	   !ipcbus_view_int(ipcbus_view_get(mode,"virtual_width"),&virtual_width)||
	   !ipcbus_view_int(ipcbus_view_get(mode,"virtual_height"),&virtual_height)||
	   !ipcbus_view_int(ipcbus_view_get(mode,"xoffset"),&xoffset)||
	   !ipcbus_view_int(ipcbus_view_get(mode,"yoffset"),&yoffset))
		return EINVAL;
	if(width<0||height<0||virtual_width<width||virtual_height<height||
	   xoffset<0||yoffset<0)return EINVAL;
	if((uint64_t)width!=current->width||(uint64_t)height!=current->height||
	   (uint64_t)virtual_width!=current->width||
	   (uint64_t)virtual_height!=current->height||xoffset||yoffset)
		return EOPNOTSUPP;
	return 0;
}

static int fb_session_set_mode_call(ipcbus_kcall*call,void*priv){
	struct fb_session*session=priv;
	ipcbus_view mode=ipcbus_view_get(ipcbus_kcall_request(call),"mode");
	display_mode current;
	ipcbus_writer w;
	const void*data;
	size_t length;
	fbdev*fb;
	int r;
	if((r=fb_session_enter(session,call,&fb)))return -r;
	if(ipcbus_view_type(mode)!=IPCBUS_TYPE_MAP)return -EINVAL;
	if((r=display_mode_current(fb->display,NULL,&current)))return -r;
	if((r=fb_mode_check(&current,mode)))return -r;
	ipcbus_writer_init(&w,NULL,0);
	r=fb_write_mode(&w,fb);
	if(!r)r=ipcbus_writer_finish(&w,&data,&length);
	if(!r)r=ipcbus_kcall_reply(call,data,length);
	ipcbus_writer_fini(&w);
	if(!r)ipcbus_collection_changed(&fb_root,session->object->path);
	return r?-r:0;
}

static int fb_session_pan_call(ipcbus_kcall*call,void*priv){
	struct fb_session*session=priv;
	ipcbus_view request=ipcbus_kcall_request(call);
	int64_t xoffset,yoffset;
	fbdev*fb;
	int r;
	if((r=fb_session_enter(session,call,&fb)))return -r;
	if(!ipcbus_view_int(ipcbus_view_get(request,"xoffset"),&xoffset)||
	   !ipcbus_view_int(ipcbus_view_get(request,"yoffset"),&yoffset)||
	   xoffset<0||yoffset<0)return -EINVAL;
	return -(r=fbdev_pan(fb,(size_t)xoffset,(size_t)yoffset));
}

static int fb_session_blank_call(ipcbus_kcall*call,void*priv){
	struct fb_session*session=priv;
	ipcbus_view value=ipcbus_view_get(ipcbus_kcall_request(call),"value");
	bool blank;
	fbdev*fb;
	ipcbus_writer w;
	const void*data;
	size_t length;
	int r;
	if((r=fb_session_enter(session,call,&fb)))return -r;
	if(!ipcbus_view_bool(value,&blank))return -EINVAL;
	if((r=fbdev_blank(fb,blank)))return -r;
	ipcbus_writer_init(&w,NULL,0);
	ipcbus_write_map_begin(&w);ipcbus_write_map_end(&w);
	r=w.error;
	if(!r)r=ipcbus_writer_finish(&w,&data,&length);
	if(!r)r=ipcbus_kcall_reply(call,data,length);
	ipcbus_writer_fini(&w);
	return r?-r:0;
}

static int fb_pixel_range(fbdev*fb,int64_t offset,int64_t length,
	size_t*done){
	fbdev_info info;
	unsigned bytes;
	int r;
	if(offset<0||length<=0||(uint64_t)length>FB_PIXEL_MAX)return EINVAL;
	if((r=fbdev_info_get(fb,&info)))return r;
	bytes=info.bits_per_pixel/8;
	if(!bytes||((uint64_t)offset%bytes)||((uint64_t)length%bytes))return EINVAL;
	if((uint64_t)offset>info.size||(uint64_t)length>info.size-(uint64_t)offset)
		return ERANGE;
	*done=(size_t)length;
	return 0;
}

static int fb_session_read_pixels_call(ipcbus_kcall*call,void*priv){
	struct fb_session*session=priv;
	ipcbus_view request=ipcbus_kcall_request(call);
	int64_t offset,length;
	size_t done;
	fbdev*fb;
	ipcbus_writer w;
	const void*data;
	size_t reply_length;
	void*buffer=NULL;
	int r;
	if((r=fb_session_enter(session,call,&fb)))return -r;
	if(!ipcbus_view_int(ipcbus_view_get(request,"offset_bytes"),&offset)||
	   !ipcbus_view_int(ipcbus_view_get(request,"length"),&length))
		return -EINVAL;
	if((r=fb_pixel_range(fb,offset,length,&done)))return -r;
	if(!(buffer=malloc(done)))return -ENOMEM;
	if((r=fbdev_pixels_read(fb,(size_t)offset,buffer,done,&done)))goto out;
	ipcbus_writer_init(&w,NULL,0);
	ipcbus_write_blob(&w,buffer,done);
	r=w.error;
	if(!r)r=ipcbus_writer_finish(&w,&data,&reply_length);
	if(!r)r=ipcbus_kcall_reply(call,data,reply_length);
	ipcbus_writer_fini(&w);
out:
	free(buffer);
	return r?-r:0;
}

static int fb_session_write_pixels_call(ipcbus_kcall*call,void*priv){
	struct fb_session*session=priv;
	ipcbus_view request=ipcbus_kcall_request(call);
	int64_t offset;
	const void*blob;
	size_t length,done;
	fbdev*fb;
	ipcbus_writer w;
	const void*data;
	int r;
	if((r=fb_session_enter(session,call,&fb)))return -r;
	if(!ipcbus_view_int(ipcbus_view_get(request,"offset_bytes"),&offset)||
	   !(blob=ipcbus_view_blob(ipcbus_view_get(request,"data"),&length)))
		return -EINVAL;
	if((r=fb_pixel_range(fb,offset,(int64_t)length,&done)))return -r;
	if((r=fbdev_pixels_write(fb,(size_t)offset,blob,length,&done)))return -r;
	ipcbus_writer_init(&w,NULL,0);
	ipcbus_write_map_begin(&w);
	ipcbus_write_key(&w,"written");ipcbus_write_int(&w,done);
	ipcbus_write_map_end(&w);
	r=w.error;
	if(!r)r=ipcbus_writer_finish(&w,&data,&length);
	if(!r)r=ipcbus_kcall_reply(call,data,length);
	ipcbus_writer_fini(&w);
	return r?-r:0;
}

static int fb_session_map_call(ipcbus_kcall*call,void*priv){
	struct fb_session*session=priv;
	fbdev*fb;
	int r;
	if((r=fb_session_enter(session,call,&fb)))return -r;
	(void)fb;
	return -EOPNOTSUPP;
}

static void fb_session_frame_notify(display_frame_listener*listener,
	display_frame_event event,const display_frame_state*state,uint64_t cookie){
	struct fb_session*session=listener->private;
	struct fb_ipcbus_object*object=session->object;
	fb_session_event queued={0};
	unsigned next;
	(void)cookie;
	if(!state||__atomic_load_n(&session->stopping,__ATOMIC_ACQUIRE))return;
	if(event==DISPLAY_FRAME_DISCONNECTED){
		queued.type=FB_EVENT_HOTPLUG;
		queued.connected=false;
	}else{
		uint64_t previous=__atomic_load_n(&session->vblank_sequence,
			__ATOMIC_RELAXED);
		if(state->sequence==previous&&event!=DISPLAY_FRAME_CHANGED)return;
		__atomic_store_n(&session->vblank_sequence,state->sequence,
			__ATOMIC_RELEASE);
		__atomic_store_n(&session->vblank_ns,state->timestamp_ns,
			__ATOMIC_RELEASE);
		queued.type=FB_EVENT_VBLANK;
		queued.connected=state->connected;
		queued.monotonic_ns=state->timestamp_ns;
		queued.refresh_millihz=state->rate_millihz;
	}
	spinlock_lock(&object->lock);
	next=(session->head+1U)%FB_EVENT_CAPACITY;
	if(next==session->tail)session->dropped++;
	else{
		queued.sequence=++session->sequence;
		session->queue[session->head]=queued;
		session->head=next;
		if(!session->wake_pending){
			session->wake_pending=true;
			if(!queue_work(system_wq,&session->wake_work))
				session->wake_pending=false;
		}
	}
	spinlock_unlock(&object->lock);
	wait_queue_wake_all(&session->vblank_wait);
}

static int fb_session_wait_vblank_call(ipcbus_kcall*call,void*priv){
	struct fb_session*session=priv;
	ipcbus_view request=ipcbus_kcall_request(call);
	int64_t timeout;
	display_frame_state state;
	fbdev*fb;
	ipcbus_writer w;
	const void*data;
	size_t length;
	uint64_t start,cookie;
	int r;
	if((r=fb_session_enter(session,call,&fb)))return -r;
	if(!ipcbus_view_int(ipcbus_view_get(request,"timeout_ms"),&timeout)||
	   timeout<0||timeout>FB_VBLANK_MAX_MS)return -EINVAL;
	if((r=display_frame_get(fb->display,&state)))return -EOPNOTSUPP;
	if(!state.connected)return -EOPNOTSUPP;
	start=__atomic_load_n(&session->vblank_sequence,__ATOMIC_ACQUIRE);
	__atomic_store_n(&session->wait_target,start,__ATOMIC_RELEASE);
	if(!timeout)
		r=__atomic_load_n(&session->vblank_sequence,__ATOMIC_ACQUIRE)==start?
			ETIMEDOUT:0;
	else{
		cookie=start+1;
		r=display_frame_request(&session->listener,state.generation,cookie,0);
		if(!r)r=wait_event_timeout(&session->vblank_wait,
			!fb_session_active(session)||
			__atomic_load_n(&session->vblank_sequence,__ATOMIC_ACQUIRE)!=
			start,timeout);
		if(r==ETIMEDOUT)display_frame_cancel(&session->listener,cookie);
	}
	if(!fb_session_active(session))return -ESTALE;
	if(r)return -r;
	ipcbus_writer_init(&w,NULL,0);
	ipcbus_write_map_begin(&w);
	ipcbus_write_key(&w,"sequence");
	ipcbus_write_int(&w,__atomic_load_n(&session->vblank_sequence,
		__ATOMIC_ACQUIRE));
	ipcbus_write_key(&w,"monotonic_ns");
	ipcbus_write_int(&w,__atomic_load_n(&session->vblank_ns,__ATOMIC_ACQUIRE));
	ipcbus_write_map_end(&w);
	r=w.error;
	if(!r)r=ipcbus_writer_finish(&w,&data,&length);
	if(!r)r=ipcbus_kcall_reply(call,data,length);
	ipcbus_writer_fini(&w);
	return r?-r:0;
}

static void fb_session_wake_work(work_struct*work){
	struct fb_session*session=container_of_work(work,struct fb_session,
		wake_work);
	struct fb_ipcbus_object*object=session->object;
	for(;;){
		fb_session_event event;
		ipcbus_writer w;
		const void*data;
		size_t length;
		spinlock_lock(&object->lock);
		if(session->closed||session->stopping||session->tail==session->head){
			session->wake_pending=false;
			spinlock_unlock(&object->lock);
			break;
		}
		event=session->queue[session->tail];
		session->tail=(session->tail+1U)%FB_EVENT_CAPACITY;
		spinlock_unlock(&object->lock);
		if(!ipcbus_kchannel_listening(session->events))continue;
		ipcbus_writer_init(&w,NULL,0);
		ipcbus_write_map_begin(&w);
		ipcbus_write_key(&w,"type");
		ipcbus_write_string(&w,event.type==FB_EVENT_VBLANK?
			"Vblank":"Hotplug");
		ipcbus_write_key(&w,"sequence");ipcbus_write_int(&w,event.sequence);
		ipcbus_write_key(&w,"monotonic_ns");
		ipcbus_write_int(&w,event.monotonic_ns);
		if(event.type==FB_EVENT_VBLANK)ipcbus_write_key(&w,"refresh_millihz"),
			ipcbus_write_int(&w,event.refresh_millihz);
		else{
			ipcbus_write_key(&w,"connected");
			ipcbus_write_bool(&w,event.connected);
		}
		ipcbus_write_map_end(&w);
		if(!ipcbus_writer_finish(&w,&data,&length))
			(void)ipcbus_kchannel_send(session->events,data,length);
		ipcbus_writer_fini(&w);
	}
}

static void fb_session_free(struct fb_session*session){
	struct fb_ipcbus_object*object;
	struct fb_session**link;
	if(!session)return;
	object=session->object;
	ipcbus_kwatch_cancel(session->watch);session->watch=NULL;
	display_frame_unlisten(&session->listener);
	if(object->fb)fbdev_backend_release(object->fb,session);
	spinlock_lock(&object->lock);
	for(link=&object->sessions;*link&&*link!=session;link=&(*link)->next);
	if(*link==session)*link=session->next;
	spinlock_unlock(&object->lock);
	ipcbus_kmethod_destroy(session->close);session->close=NULL;
	ipcbus_kmethod_destroy(session->wait_vblank);session->wait_vblank=NULL;
	ipcbus_kmethod_destroy(session->map);session->map=NULL;
	ipcbus_kmethod_destroy(session->write_pixels);session->write_pixels=NULL;
	ipcbus_kmethod_destroy(session->read_pixels);session->read_pixels=NULL;
	ipcbus_kmethod_destroy(session->blank);session->blank=NULL;
	ipcbus_kmethod_destroy(session->pan);session->pan=NULL;
	ipcbus_kmethod_destroy(session->set_mode);session->set_mode=NULL;
	ipcbus_kproperty_destroy(session->capabilities);session->capabilities=NULL;
	ipcbus_kproperty_destroy(session->state);session->state=NULL;
	ipcbus_kproperty_destroy(session->owner_bus_prop);
	session->owner_bus_prop=NULL;
	ipcbus_kchannel_destroy(session->events);session->events=NULL;
	fb_object_put(object);
	free(session);
}

static void fb_session_destroy(struct fb_session*session){
	if(!session)return;
	(void)cancel_work_sync(&session->wake_work);
	(void)cancel_work_sync(&session->destroy_work);
	fb_session_free(session);
}

static void fb_session_destroy_work(work_struct*work){
	fb_session_destroy(container_of_work(work,struct fb_session,
		destroy_work));
}

static void fb_session_queue_destroy(struct fb_session*session){
	if(!session||__atomic_exchange_n(&session->destroy_queued,true,
	   __ATOMIC_ACQ_REL))return;
	__atomic_store_n(&session->stopping,true,__ATOMIC_RELEASE);
	(void)queue_work(system_wq,&session->destroy_work);
}

static int fb_session_close_call(ipcbus_kcall*call,void*priv){
	struct fb_session*session=priv;
	struct fb_ipcbus_object*object=session->object;
	ipcbus_writer w;
	const void*data;
	size_t length;
	int r;
	if(ipcbus_kcall_bus(call)!=session->owner_bus)return -EACCES;
	spinlock_lock(&object->lock);
	__atomic_store_n(&session->closed,true,__ATOMIC_RELEASE);
	spinlock_unlock(&object->lock);
	wait_queue_wake_all(&session->vblank_wait);
	fb_session_queue_destroy(session);
	ipcbus_writer_init(&w,NULL,0);
	ipcbus_write_map_begin(&w);ipcbus_write_map_end(&w);
	r=w.error;
	if(!r)r=ipcbus_writer_finish(&w,&data,&length);
	if(!r)r=ipcbus_kcall_reply(call,data,length);
	ipcbus_writer_fini(&w);
	return r?-r:0;
}

static void fb_session_gone(uint64_t bus,void*priv){
	struct fb_session*session=priv;
	struct fb_ipcbus_object*object=session->object;
	(void)bus;
	spinlock_lock(&object->lock);
	__atomic_store_n(&session->closed,true,__ATOMIC_RELEASE);
	spinlock_unlock(&object->lock);
	wait_queue_wake_all(&session->vblank_wait);
	fb_session_queue_destroy(session);
}

static int fb_session_methods_create(struct fb_session*session){
	int r;
	if((r=ipcbus_kmethod_create_mode(session->path,"SetMode",0,0600,
	   fb_session_set_mode_call,session,&session->set_mode)))return r;
	if((r=ipcbus_kmethod_create_mode(session->path,"Pan",0,0600,
	   fb_session_pan_call,session,&session->pan)))return r;
	if((r=ipcbus_kmethod_create_mode(session->path,"Blank",0,0600,
	   fb_session_blank_call,session,&session->blank)))return r;
	if((r=ipcbus_kmethod_create_mode(session->path,"ReadPixels",0,0600,
	   fb_session_read_pixels_call,session,&session->read_pixels)))return r;
	if((r=ipcbus_kmethod_create_mode(session->path,"WritePixels",0,0600,
	   fb_session_write_pixels_call,session,&session->write_pixels)))return r;
	if((r=ipcbus_kmethod_create_mode(session->path,"Map",0,0600,
	   fb_session_map_call,session,&session->map)))return r;
	if((r=ipcbus_kmethod_create_mode(session->path,"WaitVblank",0,0600,
	   fb_session_wait_vblank_call,session,&session->wait_vblank)))return r;
	return ipcbus_kmethod_create_mode(session->path,"Close",0,0600,
		fb_session_close_call,session,&session->close);
}

static int fb_session_create(struct fb_ipcbus_object*object,ipcbus_kcall*call){
	struct fb_session*session=NULL;
	ipcbus_writer w;
	const void*data;
	size_t length;
	uint64_t instance,bus=ipcbus_kcall_bus(call);
	int r;
	if(!(session=zalloc(sizeof(*session))))return -ENOMEM;
	INIT_WORK(&session->wake_work,fb_session_wake_work);
	INIT_WORK(&session->destroy_work,fb_session_destroy_work);
	session->vblank_wait=(wait_queue)wait_queue_initiator("fb-vblank");
	session->owner_bus=bus;
	session->object=object;
	session->listener.notify=fb_session_frame_notify;
	session->listener.private=session;
	fb_object_get(object);
	do{
		instance=__atomic_add_fetch(&next_session,1,__ATOMIC_ACQ_REL);
	}while(!instance);
	session->instance=instance;
	if(snprintf(session->path,sizeof(session->path),"%s/"FB_SESSION_NAME
	   "/%llx",object->path,(unsigned long long)instance)>=
	   (int)sizeof(session->path)){
		r=ENAMETOOLONG;
		goto fail;
	}
	if((r=ipcbus_kchannel_create_mode(session->path,"Events",0400,
	   &session->events)))goto fail;
	ipcbus_writer_init(&w,NULL,0);
	ipcbus_write_int(&w,bus);
	r=w.error;
	if(!r)r=ipcbus_writer_finish(&w,&data,&length);
	if(!r)r=ipcbus_kproperty_create_mode(session->path,"OwnerBus",
		IPCBUS_PROP_READONLY,0400,data,length,NULL,NULL,
		&session->owner_bus_prop);
	ipcbus_writer_fini(&w);
	if(r)goto fail;
	if((r=ipcbus_kproperty_create_lazy(session->path,"State",
	   IPCBUS_PROP_READONLY,0400,NULL,fb_session_state_read,session,
	   &session->state)))goto fail;
	if((r=ipcbus_kproperty_create_lazy(session->path,"Capabilities",
	   IPCBUS_PROP_READONLY,0400,NULL,fb_session_capabilities_read,session,
	   &session->capabilities)))goto fail;
	if((r=fb_session_methods_create(session)))goto fail;
	if((r=fbdev_backend_acquire(object->fb,session,bus,true,
	   session->path)))goto fail;
	if((r=display_frame_listen(object->fb->display,&session->listener)))goto fail;
	ipcbus_kproperty_set_owner_bus(session->owner_bus_prop,bus);
	ipcbus_kproperty_set_owner_bus(session->state,bus);
	ipcbus_kproperty_set_owner_bus(session->capabilities,bus);
	ipcbus_kchannel_set_owner_bus(session->events,bus);
	ipcbus_kmethod_set_owner_bus(session->set_mode,bus);
	ipcbus_kmethod_set_owner_bus(session->pan,bus);
	ipcbus_kmethod_set_owner_bus(session->blank,bus);
	ipcbus_kmethod_set_owner_bus(session->read_pixels,bus);
	ipcbus_kmethod_set_owner_bus(session->write_pixels,bus);
	ipcbus_kmethod_set_owner_bus(session->map,bus);
	ipcbus_kmethod_set_owner_bus(session->wait_vblank,bus);
	ipcbus_kmethod_set_owner_bus(session->close,bus);
	spinlock_lock(&object->lock);
	if(object->removed){
		spinlock_unlock(&object->lock);
		r=ENODEV;
		goto fail;
	}
	session->next=object->sessions;
	object->sessions=session;
	spinlock_unlock(&object->lock);
	ipcbus_writer_init(&w,NULL,0);
	ipcbus_write_map_begin(&w);
	ipcbus_write_key(&w,"path");ipcbus_write_string(&w,session->path);
	ipcbus_write_key(&w,"instance");ipcbus_write_int(&w,session->instance);
	ipcbus_write_map_end(&w);
	r=ipcbus_writer_finish(&w,&data,&length);
	if(!r)r=ipcbus_kcall_reply(call,data,length);
	if(!r)r=ipcbus_kcall_watch_bus(call,fb_session_gone,session,
		&session->watch);
	ipcbus_writer_fini(&w);
	if(r==EINVAL)r=0;
	if(r){
		spinlock_lock(&object->lock);
		__atomic_store_n(&session->closed,true,__ATOMIC_RELEASE);
		spinlock_unlock(&object->lock);
		fb_session_queue_destroy(session);
	}
	return -r;
fail:
	fb_session_destroy(session);
	return -r;
}

static int fb_object_acquire_call(ipcbus_kcall*call,void*priv){
	struct fb_ipcbus_object*object=priv;
	if(!object->fb)return -ENODEV;
	return fb_session_create(object,call);
}

static void fb_object_members_destroy(struct fb_ipcbus_object*object){
	ipcbus_kmethod_destroy(object->acquire);object->acquire=NULL;
	ipcbus_kproperty_destroy(object->capabilities);
	object->capabilities=NULL;
	ipcbus_kproperty_destroy(object->state);object->state=NULL;
	ipcbus_kproperty_destroy(object->mode);object->mode=NULL;
	ipcbus_kproperty_destroy(object->info);object->info=NULL;
	ipcbus_kproperty_destroy(object->instance_prop);object->instance_prop=NULL;
	ipcbus_kproperty_destroy(object->device);object->device=NULL;
}

static int fb_object_create(fbdev*fb){
	struct fb_ipcbus_object*object;
	uint64_t instance;
	int r=0;
	if(!(object=zalloc(sizeof(*object))))return ENOMEM;
	spinlock_init(&object->lock);
	spinlock_init(&object->ref_lock);
	object->refs_wait=wait_queue_initiator("fb-ipcbus-refs");
	object->refs=1;
	object->fb=fb;
	do{instance=__atomic_add_fetch(&next_instance,1,__ATOMIC_ACQ_REL);}
	while(!instance);
	object->instance=instance;
	if((r=kobject_bus_path(object->path,sizeof(object->path),FB_BUS_PATH,
	   fb->display->id)))goto fail;
	if((r=kobject_bus_path(object->device_path,sizeof(object->device_path),
	   "/kernel/device",fb->display->id)))goto fail;
	if(!r)r=ipcbus_kproperty_create_lazy(object->path,"Device",
		IPCBUS_PROP_READONLY,0444,NULL,fb_property_string_read,
		object->device_path,&object->device);
	if(!r)r=ipcbus_kproperty_create_lazy(object->path,"Instance",
		IPCBUS_PROP_READONLY,0444,NULL,fb_object_instance_read,object,
		&object->instance_prop);
	if(!r)r=ipcbus_kproperty_create_lazy(object->path,"Info",
		IPCBUS_PROP_READONLY,0444,NULL,fb_object_info_read,object,
		&object->info);
	if(!r)r=ipcbus_kproperty_create_lazy(object->path,"Mode",
		IPCBUS_PROP_READONLY,0444,NULL,fb_object_mode_read,object,
		&object->mode);
	if(!r)r=ipcbus_kproperty_create_lazy(object->path,"State",
		IPCBUS_PROP_READONLY,0444,NULL,fb_object_state_read,object,
		&object->state);
	if(!r)r=ipcbus_kproperty_create_lazy(object->path,"Capabilities",
		IPCBUS_PROP_READONLY,0444,NULL,fb_object_capabilities_read,object,
		&object->capabilities);
	if(!r)r=ipcbus_kmethod_create_mode(object->path,"Acquire",0,0600,
		fb_object_acquire_call,object,&object->acquire);
	if(r)goto fail;
	if((r=ipcbus_collection_add(&fb_root,object->path,
	   (uint32_t)instance)))goto fail;
	spinlock_lock(&fb_pointer_lock);
	if(fb->ipcbus)r=EEXIST;
	else fb->ipcbus=object;
	spinlock_unlock(&fb_pointer_lock);
	if(r){
		ipcbus_collection_remove(&fb_root,object->path);
		goto fail;
	}
	return 0;
fail:
	fb_object_members_destroy(object);
	free(object);
	return r;
}

int fb_ipcbus_register(fbdev*fb){
	int r;
	if(!fb)return EINVAL;
	if((r=fb_root_prepare()))return r;
	return fb_object_create(fb);
}

void fb_ipcbus_unregister(fbdev*fb){
	struct fb_ipcbus_object*object;
	struct fb_session*session;
	if(!fb)return;
	spinlock_lock(&fb_pointer_lock);
	object=fb->ipcbus;
	fb->ipcbus=NULL;
	spinlock_unlock(&fb_pointer_lock);
	if(!object)return;
	spinlock_lock(&object->lock);
	object->removed=true;
	for(session=object->sessions;session;session=session->next){
		__atomic_store_n(&session->closed,true,__ATOMIC_RELEASE);
		wait_queue_wake_all(&session->vblank_wait);
		fb_session_queue_destroy(session);
	}
	spinlock_unlock(&object->lock);
	ipcbus_collection_remove(&fb_root,object->path);
	fb_object_members_destroy(object);
	fb_object_wait_sessions(object);
	spinlock_lock(&object->lock);
	object->fb=NULL;
	spinlock_unlock(&object->lock);
	fb_object_put(object);
}

REGISTER_IPCBUS_NAMESPACE(fb,FB_BUS_PATH,fb_root_prepare);
