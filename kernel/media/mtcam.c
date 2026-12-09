/* SPDX-License-Identifier: LGPL-3.0-or-later */
#define TAG "mtcam"
#include<defines.h>
#include<errno.h>
#include<stdlib.h>
#include<string.h>
#include<kernel/core/log.h>
#include<kernel/media/mtcam.h>
#include<kernel/time/timer.h>
#include"core-internal.h"

#define MTCAM_MAX_DIMENSION 4096U
#define MTCAM_SETTINGS_MAX 256U

typedef struct mtcam_state{
	uint32_t width,height;
	uint8_t settings[MTCAM_SETTINGS_MAX];
	size_t settings_len;
	uint32_t sequence;
}mtcam_state;

static media_device*mtcam_device;
static ipcbus_kproperty*mtcam_devices_property;
static ipcbus_kproperty*mtcam_graph_property;
static ipcbus_kproperty*mtcam_sensors_property;
static ipcbus_kproperty*mtcam_state_property;
static ipcbus_kmethod*mtcam_create_method;
static bool mtcam_camera_ready;

static const char*const mtcam_profiles[]={"virtual",NULL};
static const char*const mtcam_coded[]={"raw",NULL};
static const char*const mtcam_modifiers[]={"linear",NULL};
static const media_caps_raw mtcam_raw[]={
	{.fourcc="RGGB",.modifiers=mtcam_modifiers},
	{.fourcc="NV12",.modifiers=mtcam_modifiers},
	{.fourcc="STAT",.modifiers=mtcam_modifiers},
};
static const char*const mtcam_features[]={"test-pattern","latest-settings",
	"metadata",NULL};

static const media_caps mtcam_caps[]={{
	.codec="camera",.direction="capture",.model="virtual",
	.profiles=mtcam_profiles,.coded_formats=mtcam_coded,
	.max_bitstream_size=0,.raw=mtcam_raw,.nraw=ARRAY_SIZE(mtcam_raw),
	.width={16,MTCAM_MAX_DIMENSION,8},.height={16,MTCAM_MAX_DIMENSION,8},
	.max_mbps = 0, .max_sessions = 4,
	.frame_slots = { 1, MTCAM_MAX_STREAMS, 0 },
	.bitstream_slots=0,.align={8,8,8},.features=mtcam_features,
}};

static const media_device_info mtcam_info={
	.driver="mtcam",.bus_info="virtual",.model="vimc-style test camera",
	.firmware="none",.version=1,.flags=0,
};

static int mtcam_configure(media_session*session,ipcbus_view config,
	media_format*out){
	mtcam_state*state=media_session_priv(session);
	if(!state){
		state=zalloc(sizeof(*state));
		if(!state)return ENOMEM;
		media_session_set_priv(session,state);
	}
	int64_t width=64,height=64;
	ipcbus_view w=ipcbus_view_get(config,"width");
	ipcbus_view h=ipcbus_view_get(config,"height");
	if(w.at&&!ipcbus_view_int(w,&width))return EINVAL;
	if(h.at&&!ipcbus_view_int(h,&height))return EINVAL;
	if(width<16||width>MTCAM_MAX_DIMENSION||height<16||
	   height>MTCAM_MAX_DIMENSION||(width%8)||(height%8))return EINVAL;
	state->width=(uint32_t)width;
	state->height=(uint32_t)height;
	*out=(media_format){.width=state->width,.height=state->height,
		.coded_min_buffers=0,.raw_min_buffers=1,.coded_format="raw",
		.raw_fourcc="RGGB"};
	return 0;
}

static void mtcam_fill_pattern(void*buffer,uint64_t size,uint32_t width,
	uint32_t height,uint32_t sequence){
	uint8_t*p=buffer;
	for(uint64_t i=0;i<size;i++){
		uint32_t x=(uint32_t)(i%width),y=(uint32_t)((i/width)%height);
		p[i]=(uint8_t)((x*3+y*5+sequence*7+((i>=width*height)?0xa5:0))&
			0xff);
	}
}

static int mtcam_capture(media_session*session,mtcam_state*state,
	media_job*job){
	(void)session;
	size_t param_size=0;
	const void*params=media_job_param(job,&param_size);
	if(params&&param_size){
		if(param_size>sizeof(state->settings))return E2BIG;
		memcpy(state->settings,params,param_size);
		state->settings_len=param_size;
	}
	uint32_t sequence=++state->sequence;
	timespec now={0};
	kernel_clock_gettime(CLOCK_MONOTONIC,&now);
	uint64_t mono_ns=(uint64_t)now.tv_sec*1000000000ULL+now.tv_nsec;
	uint32_t meta_offset=(sequence%8)*MTCAM_RESULT_SIZE;
	mtcam_result result={.request_id=sequence,.sequence=sequence,
		.sof_ns=mono_ns,.frame_duration_ns=16666667,
		.exposure_applied=state->settings_len?state->settings[0]:0,
		.streams=job->sqe.nr_slots};
	if(meta_offset+sizeof(result)<=job->session->meta_size)
		memcpy((uint8_t*)job->session->meta+meta_offset,&result,
			sizeof(result));
	for(unsigned i=0;i<job->sqe.nr_slots;i++){
		uint16_t index=job->sqe.slots[i];
		if(index==AUX_MEDIA_SLOT_NONE)continue;
		uint64_t size=0;
		void*address=NULL;
		int r=media_job_slot_size(job,index,&size);
		if(!r)r=media_job_slot_map(job,index,true,&address);
		if(r){
			media_job_complete(job,-r,0,mono_ns,AUX_MEDIA_SLOT_NONE,
				(uint16_t)sequence,meta_offset);
			return 0;
		}
		mtcam_fill_pattern(address,size,state->width,state->height,
			sequence+i);
		media_job_cqe(job,0,AUX_CQE_FRAME,mono_ns,index,
			(uint16_t)sequence,meta_offset);
	}
	media_job_complete(job,0,AUX_CQE_REQUEST_DONE,mono_ns,
		AUX_MEDIA_SLOT_NONE,(uint16_t)sequence,meta_offset);
	return 0;
}

static int mtcam_submit(media_session*session,media_job*job){
	mtcam_state*state=media_session_priv(session);
	if(!state)return ENOSYS;
	if(job->sqe.opcode==AUX_MEDIA_OP_CAPTURE)
		return mtcam_capture(session,state,job);
	if(job->sqe.opcode==AUX_MEDIA_OP_SET_PARAMS){
		size_t size=0;
		const void*params=media_job_param(job,&size);
		if(size>sizeof(state->settings))return E2BIG;
		memcpy(state->settings,params,size);
		state->settings_len=size;
		media_job_complete(job,0,0,job->sqe.pts,AUX_MEDIA_SLOT_NONE,0,0);
		return 0;
	}
	return EINVAL;
}

static void mtcam_flush(media_session*session){
	mtcam_state*state=media_session_priv(session);
	if(state)state->settings_len=0;
}

static void mtcam_close(media_session*session){
	mtcam_state*state=media_session_priv(session);
	if(!state)return;
	media_session_set_priv(session,NULL);
	free(state);
}

static const media_device_ops mtcam_ops={
	.configure=mtcam_configure,.submit=mtcam_submit,
	.flush=mtcam_flush,.close=mtcam_close,
};

static const media_device_desc mtcam_desc={
	.name="mtcam0",.info=&mtcam_info,.caps=mtcam_caps,
	.ncaps=ARRAY_SIZE(mtcam_caps),.ops=&mtcam_ops,.max_sessions=4,
};

int mtcam_media_init(void){
	static bool initializing;
	if(mtcam_device)return 0;
	if(initializing)return 0;
	initializing=true;
	int r=media_device_register(&mtcam_desc,&mtcam_device);
	if(r)mtcam_device=NULL;
	initializing=false;
	return r;
}

static int mtcam_root_read(ipcbus_writer*w,const ipcbus_kread*read,void*priv){
	(void)read;(void)priv;
	ipcbus_write_array_begin(w);
	if(mtcam_device)ipcbus_write_string(w,"/kernel/camera/mtcam0");
	ipcbus_write_array_end(w);
	return w->error;
}

static int mtcam_graph_read(ipcbus_writer*w,const ipcbus_kread*read,
	void*priv){
	(void)read;(void)priv;
	ipcbus_write_map_begin(w);
	ipcbus_write_key(w,"entities");
	ipcbus_write_array_begin(w);
	static const char*const names[]={"sensor","debayer","scaler","output0",
		"output1","stats"};
	static const char*const functions[]={"sensor","proc","proc","output",
		"output","stats"};
	for(size_t i=0;i<ARRAY_SIZE(names);i++){
		ipcbus_write_map_begin(w);
		ipcbus_write_key(w,"id");ipcbus_write_int(w,(int64_t)i);
		ipcbus_write_key(w,"name");ipcbus_write_string(w,names[i]);
		ipcbus_write_key(w,"function");ipcbus_write_string(w,functions[i]);
		ipcbus_write_key(w,"pads");
		ipcbus_write_array_begin(w);
		ipcbus_write_int(w,0);
		if(i<2||i==4)ipcbus_write_int(w,1);
		ipcbus_write_array_end(w);
		ipcbus_write_map_end(w);
	}
	ipcbus_write_array_end(w);
	ipcbus_write_key(w,"links");
	ipcbus_write_array_begin(w);
	for(unsigned i=0;i<5;i++){
		ipcbus_write_map_begin(w);
		ipcbus_write_key(w,"src");ipcbus_write_int(w,i);
		ipcbus_write_key(w,"dst");ipcbus_write_int(w,i+1);
		ipcbus_write_key(w,"enabled");ipcbus_write_int(w,1);
		ipcbus_write_map_end(w);
	}
	ipcbus_write_array_end(w);
	ipcbus_write_map_end(w);
	return w->error;
}

static int mtcam_sensors_read(ipcbus_writer*w,const ipcbus_kread*read,
	void*priv){
	(void)read;(void)priv;
	ipcbus_write_array_begin(w);
	ipcbus_write_map_begin(w);
	ipcbus_write_key(w,"entity");ipcbus_write_int(w,0);
	ipcbus_write_key(w,"model");ipcbus_write_string(w,"mtcam-sensor");
	ipcbus_write_key(w,"position");ipcbus_write_string(w,"back");
	ipcbus_write_key(w,"orientation");ipcbus_write_int(w,0);
	ipcbus_write_key(w,"cfa");ipcbus_write_string(w,"rggb");
	ipcbus_write_key(w,"bit_depth");ipcbus_write_int(w,10);
	ipcbus_write_map_end(w);
	ipcbus_write_array_end(w);
	return w->error;
}

static int mtcam_state_read(ipcbus_writer*w,const ipcbus_kread*read,
	void*priv){
	(void)read;(void)priv;
	unsigned sessions=0;
	if(mtcam_device){
		mutex_lock_uninterruptible(&mtcam_device->lock);
		sessions=mtcam_device->nsessions;
		mutex_unlock(&mtcam_device->lock);
	}
	ipcbus_write_map_begin(w);
	ipcbus_write_key(w,"sessions");ipcbus_write_int(w,sessions);
	ipcbus_write_key(w,"power");ipcbus_write_string(w,"on");
	ipcbus_write_key(w,"error");ipcbus_write_int(w,0);
	ipcbus_write_map_end(w);
	return w->error;
}

static int mtcam_camera_create(ipcbus_kcall*call,void*priv){
	(void)priv;
	if(!mtcam_device)return -ENODEV;
	return media_device_create_session(mtcam_device,call);
}

static int mtcam_camera_init(void){
	int r=0;
	if(!mtcam_camera_ready){
		r=mtcam_media_init();
		if(!r)r=ipcbus_kproperty_create_lazy("/kernel/camera","Devices",
			IPCBUS_PROP_READONLY,0444,NULL,mtcam_root_read,NULL,
			&mtcam_devices_property);
		if(!r)r=ipcbus_kproperty_create_lazy("/kernel/camera/mtcam0",
			"Graph",IPCBUS_PROP_READONLY,0444,NULL,mtcam_graph_read,
			NULL,&mtcam_graph_property);
		if(!r)r=ipcbus_kproperty_create_lazy("/kernel/camera/mtcam0",
			"Sensors",IPCBUS_PROP_READONLY,0444,NULL,
			mtcam_sensors_read,NULL,&mtcam_sensors_property);
		if(!r)r=ipcbus_kproperty_create_lazy("/kernel/camera/mtcam0",
			"State",IPCBUS_PROP_READONLY,0444,NULL,mtcam_state_read,
			NULL,&mtcam_state_property);
		if(!r)r=ipcbus_kmethod_create_mode("/kernel/camera/mtcam0",
			"CreateSession",0,0666,mtcam_camera_create,NULL,
			&mtcam_create_method);
		if(!r)mtcam_camera_ready=true;
	}
	return r;
}

REGISTER_IPCBUS_NAMESPACE(camera,"/kernel/camera",mtcam_camera_init);
