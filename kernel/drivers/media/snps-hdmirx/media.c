/* SPDX-License-Identifier: GPL-2.0-or-later */
#include"snps-hdmirx.h"

/*
 * Lock order is session->lock, then control_lock, then state_lock.  The
 * receiver worker releases control_lock before publishing media events, so
 * event delivery never inverts this order.
 */

struct hdmirx_media_session{
	bool configured;
	uint32_t width,height;
	unsigned format;
	uint64_t sequence,generation;
	bool dma_error_reported,closing;
	unsigned refs;
};

#ifdef CONFIG_SELFTEST
static void(*hdmirx_signal_test_hook)(void*);
static void*hdmirx_signal_test_data;
static void(*hdmirx_signal_after_unlock_test_hook)(void*);
static void*hdmirx_signal_after_unlock_test_data;
static void(*hdmirx_configure_test_hook)(void*);
static void*hdmirx_configure_test_data;
static void(*hdmirx_configure_control_test_hook)(void*);
static void*hdmirx_configure_control_test_data;

void hdmirx_media_signal_test_set_hook(void(*hook)(void*),void*data){
	hdmirx_signal_test_hook=hook;
	hdmirx_signal_test_data=data;
}
void hdmirx_media_signal_after_unlock_test_set_hook(void(*hook)(void*),void*data){
	hdmirx_signal_after_unlock_test_hook=hook;
	hdmirx_signal_after_unlock_test_data=data;
}
void hdmirx_media_configure_test_set_hook(void(*hook)(void*),void*data){
	hdmirx_configure_test_hook=hook;
	hdmirx_configure_test_data=data;
}
void hdmirx_media_configure_control_test_set_hook(void(*hook)(void*),void*data){
	hdmirx_configure_control_test_hook=hook;
	hdmirx_configure_control_test_data=data;
}
#endif

static const char*const hdmirx_profiles[]={"hdmi",NULL};
static const char*const hdmirx_coded[]={"raw",NULL};
static const char*const hdmirx_modifiers[]={"linear",NULL};
static const media_caps_raw hdmirx_raw[]={
	{.fourcc="RGB3",.modifiers=hdmirx_modifiers},
};
static const char*const hdmirx_features[]={
	"edid-config", "source-change", "frame-events", NULL,
};
static const media_caps hdmirx_caps[]={
	{
		.codec="hdmi",.direction="capture",.model="synopsys",
		.profiles=hdmirx_profiles,.coded_formats=hdmirx_coded,
		.max_bitstream_size=0,.raw=hdmirx_raw,
		.nraw=ARRAY_SIZE(hdmirx_raw),
		.width={1,HDMIRX_MAX_WIDTH,1},.height={1,HDMIRX_MAX_HEIGHT,1},
		.max_mbps=600000,.max_sessions=1,.frame_slots={1,1,0},
		.bitstream_slots=0,.align={64,2,64},.features=hdmirx_features,
	},
};

static const media_device_info hdmirx_info={
	.driver="snps-hdmirx",.bus_info="platform",.model="Synopsys HDMI receiver",
	.firmware="none",.version=1,.flags=0,
};

static const char*hdmirx_fourcc(unsigned format){
	switch(format){
		case HDMIRX_PIXEL_FORMAT_RGB888:default:return "RGB3";
	}
}

static int hdmirx_format_for(const char*fourcc,unsigned*format){
	if(!fourcc||!format)return EINVAL;
	if(!strcmp(fourcc,"RGB3")) *format=HDMIRX_PIXEL_FORMAT_RGB888;
	else return EINVAL;
	return 0;
}

static int hdmirx_media_configure(media_session*session,ipcbus_view config,
	media_format*out){
	snps_hdmirx*rx=media_device_priv(media_session_device(session));
	hdmirx_media_session*state=media_session_priv(session);
	hdmirx_edid edid={0};
	hdmirx_timing timing;
	unsigned format,depth,stride_y,stride_uv,y_size,uv_offset,frame_size;
	unsigned current_format;
	bool interlaced,hdmi_mode;
	int64_t width=0,height=0;
	int r;
	if(!rx||!out||!config.at||ipcbus_view_type(config)!=IPCBUS_TYPE_MAP)
		return EINVAL;
	if(!state){
		state=zalloc(sizeof(*state));
		if(!state)return ENOMEM;
		media_session_set_priv(session,state);
	}
	if(ipcbus_view_get(config,"edid").at){
		size_t length=0;
		const void*blob=ipcbus_view_blob(ipcbus_view_get(config,"edid"),&length);
		if(!blob||length>sizeof(edid.data)||length%HDMIRX_EDID_BLOCK_SIZE)
			return EINVAL;
		edid.blocks=(uint32_t)(length/HDMIRX_EDID_BLOCK_SIZE);
		memcpy(edid.data,blob,length);
	}
	const char*format_name=ipcbus_view_string(
		ipcbus_view_get(config,"format"),NULL);
	if(format_name){
		if((r=hdmirx_format_for(format_name,&format))!=0)return r;
	}
#ifdef CONFIG_SELFTEST
	if(hdmirx_configure_test_hook)
		hdmirx_configure_test_hook(hdmirx_configure_test_data);
#endif
	uintn_t flags=spinlock_lock_irqsave(&rx->state_lock);
#ifdef CONFIG_SELFTEST
	hdmirx_state_lock_test_probe(rx);
#endif
	timing=rx->timing;
	current_format=rx->pixel_format;
	format= format_name?format:rx->pixel_format;
	depth=rx->color_depth;
	interlaced=rx->interlaced;
	hdmi_mode=rx->hdmi_mode;
	bool ready=rx->ready&&!rx->removing&&rx->power_present&&rx->plugged&&
		rx->signal_locked;
	spinlock_unlock_irqrestore(&rx->state_lock,flags);
	if(!ready)return ENOLINK;
	if(!timing.width||!timing.height)return ENOLCK;
	ipcbus_view width_view=ipcbus_view_get(config,"width");
	ipcbus_view height_view=ipcbus_view_get(config,"height");
	if(width_view.at&&!ipcbus_view_int(width_view,&width))return EINVAL;
	if(height_view.at&&!ipcbus_view_int(height_view,&height))return EINVAL;
	if((width&&width!=(int64_t)timing.width)||
	   (height&&height!=(int64_t)timing.height))return EINVAL;
	if(format!=current_format)return EINVAL;
	if(format!=HDMIRX_PIXEL_FORMAT_RGB888)return ENOTSUP;
	if((r=hdmirx_frame_layout(format,&timing,&stride_y,&stride_uv,
		&y_size,&uv_offset,&frame_size))!=0)return r;
	if(edid.blocks){
		if((r=mutex_lock(&rx->control_lock))!=0)return r;
		flags=spinlock_lock_irqsave(&rx->state_lock);
		bool streaming=rx->streaming;
		spinlock_unlock_irqrestore(&rx->state_lock,flags);
		if(streaming)r=EBUSY;
		else {
#ifdef CONFIG_SELFTEST
			if(hdmirx_configure_control_test_hook)
				hdmirx_configure_control_test_hook(hdmirx_configure_control_test_data);
#endif
			r=hdmirx_set_edid_locked(rx,&edid);
		}
		mutex_unlock(&rx->control_lock);
		if(r)return r;
	}
	mutex_lock_uninterruptible(&rx->control_lock);
	flags=spinlock_lock_irqsave(&rx->state_lock);
	state->sequence=rx->sequence;
	state->generation=rx->stream_generation;
	spinlock_unlock_irqrestore(&rx->state_lock,flags);
	state->configured=true;
	state->width=timing.width;
	state->height=timing.height;
	state->format=format;
	rx->media_session=session;
	rx->media_state=state;
	state->closing=false;
	state->dma_error_reported=false;
	flags=spinlock_lock_irqsave(&rx->state_lock);
	rx->dma_error_latched=false;
	spinlock_unlock_irqrestore(&rx->state_lock,flags);
	mutex_unlock(&rx->control_lock);
	(void)depth;
	(void)interlaced;
	(void)hdmi_mode;
	*out=(media_format){.width=timing.width,.height=timing.height,
		.coded_min_buffers=0,.raw_min_buffers=1,.coded_format="raw",
		.raw_fourcc=hdmirx_fourcc(format)};
	return 0;
}

static bool hdmirx_frame_available(snps_hdmirx*rx,
	hdmirx_media_session*state,uint64_t sequence){
	uintn_t flags=spinlock_lock_irqsave(&rx->state_lock);
	bool ready=rx->completed_valid&&rx->streaming&&
		rx->stream_owner&&state->generation==rx->stream_generation&&
		rx->sequence>sequence;
	spinlock_unlock_irqrestore(&rx->state_lock,flags);
	return ready;
}

static int hdmirx_media_submit(media_session*session,media_job*job){
	snps_hdmirx*rx=media_device_priv(media_session_device(session));
	hdmirx_media_session*state=media_session_priv(session);
	const aux_media_sqe*sqe=media_job_sqe(job);
	uint64_t sequence;
	unsigned index,frame_size;
	uint64_t timestamp;
	void*source,*destination;
	uint64_t size;
	uint64_t tight_size;
	uint32_t dropped=0;
	int r;
	if(!rx||!state||!state->configured||!sqe||sqe->opcode!=AUX_MEDIA_OP_CAPTURE||
		sqe->nr_slots!=1||sqe->slots[0]==AUX_MEDIA_SLOT_NONE)return EINVAL;
	if((r=mutex_lock(&rx->control_lock))!=0)return r;
	uintn_t flags=spinlock_lock_irqsave(&rx->state_lock);
	bool owner=rx->stream_owner==session;
	spinlock_unlock_irqrestore(&rx->state_lock,flags);
	if(!owner){
		r=hdmirx_start_stream_locked(rx,session);
		if(!r){
			flags=spinlock_lock_irqsave(&rx->state_lock);
			state->generation=rx->stream_generation;
			state->sequence=rx->sequence;
			spinlock_unlock_irqrestore(&rx->state_lock,flags);
		}
	}else r=0;
	mutex_unlock(&rx->control_lock);
	if(r){
		if(r==EIO){
			bool report=false;
			mutex_lock_uninterruptible(&rx->control_lock);
			if(!state->dma_error_reported){
				state->dma_error_reported=true;
				report=true;
			}
			mutex_unlock(&rx->control_lock);
			if(report)media_session_fail(session,EIO);
		}
		return r;
	}
	sequence=state->sequence;
	for(;;){
		if(media_session_closing(session))return ECANCELED;
		flags=spinlock_lock_irqsave(&rx->state_lock);
		if(rx->completed_valid&&rx->streaming&&
			rx->stream_owner==session&&rx->stream_generation==state->generation&&
			rx->sequence>sequence){
			uint64_t delta=rx->sequence-sequence;
			if(delta>1){
				rx->dropped_frames+=delta-1;
				dropped=(uint32_t)MIN(delta-1,UINT32_MAX);
			}
			sequence=rx->sequence;
			state->sequence=sequence;
			index=rx->completed_buffer;
			frame_size=rx->frame_size;
			timestamp=rx->frame_timestamp_ms;
			source=(uint8_t*)rx->capture+(size_t)index*HDMIRX_MAX_FRAME_SIZE;
			spinlock_unlock_irqrestore(&rx->state_lock,flags);
			if(dropped)media_session_event(session,MEDIA_EVENT_FRAME_DROPPED,
				dropped);
			break;
		}
		bool failed=rx->dma_error_latched;
		bool streaming=rx->streaming;
		spinlock_unlock_irqrestore(&rx->state_lock,flags);
		if(failed){
			bool report=false;
			mutex_lock_uninterruptible(&rx->control_lock);
			if(!state->dma_error_reported){
				state->dma_error_reported=true;
				report=true;
			}
			mutex_unlock(&rx->control_lock);
			if(report)media_session_fail(session,EIO);
			return EIO;
		}
		if(!streaming)return ENOLINK;
		if((r=wait_event_timeout(&rx->event_wait,
			hdmirx_frame_available(rx,state,sequence),100))!=0&&r!=ETIMEDOUT)
			return r;
	}
	if((r=media_job_slot_size(job,sqe->slots[0],&size))!=0)return r;
	tight_size=(uint64_t)state->width*state->height*3U;
	if(size<tight_size)return ENOSPC;
	if((r=media_job_slot_map(job,sqe->slots[0],true,&destination))!=0)return r;
	if(state->format==HDMIRX_PIXEL_FORMAT_RGB888){
		size_t tight_stride=(size_t)state->width*3U;
		for(unsigned row=0;row<state->height;row++)
			memcpy((uint8_t*)destination+row*tight_stride,
				(uint8_t*)source+row*rx->stride_y,tight_stride);
	}else memcpy(destination,source,frame_size);
	media_job_cqe(job,0,AUX_CQE_FRAME,timestamp,sqe->slots[0],
		(uint16_t)sequence,frame_size);
	media_job_complete(job,0,AUX_CQE_REQUEST_DONE,timestamp,
		AUX_MEDIA_SLOT_NONE,(uint16_t)sequence,frame_size);
	return 0;
}

static void hdmirx_media_flush(media_session*session){
	snps_hdmirx*rx=media_device_priv(media_session_device(session));
	if(!rx)return;
	if(!mutex_lock_uninterruptible(&rx->control_lock)){
		uintn_t flags=spinlock_lock_irqsave(&rx->state_lock);
		bool owner=rx->stream_owner==session;
		spinlock_unlock_irqrestore(&rx->state_lock,flags);
		if(owner)hdmirx_stop_stream_locked(rx,false);
		mutex_unlock(&rx->control_lock);
	}
}

static void hdmirx_media_close(media_session*session){
	snps_hdmirx*rx=media_device_priv(media_session_device(session));
	hdmirx_media_session*state;
	if(!rx)return;
	hdmirx_media_flush(session);
	mutex_lock_uninterruptible(&rx->control_lock);
	state=media_session_priv(session);
	uintn_t flags=spinlock_lock_irqsave(&rx->state_lock);
	if(rx->stream_owner==session)rx->stream_owner=NULL;
	rx->dma_error_latched=false;
	spinlock_unlock_irqrestore(&rx->state_lock,flags);
	if(rx->media_session==session)rx->media_session=NULL;
	if(rx->media_state==state)rx->media_state=NULL;
	if(state){
		state->closing=true;
		media_session_set_priv(session,NULL);
	}
	mutex_unlock(&rx->control_lock);
	if(state){
		while(__atomic_load_n(&state->refs,__ATOMIC_ACQUIRE))task_msleep(1);
		free(state);
	}
}

static const media_device_ops hdmirx_media_ops={
	.configure=hdmirx_media_configure,.submit=hdmirx_media_submit,
	.flush=hdmirx_media_flush,.close=hdmirx_media_close,
};

static void hdmirx_media_desc_init(snps_hdmirx*rx,media_device_desc*desc){
	*desc=(media_device_desc){
		.name=rx->name,.info=&hdmirx_info,.caps=hdmirx_caps,
		.ncaps=ARRAY_SIZE(hdmirx_caps),.ops=&hdmirx_media_ops,
		.priv=rx,.max_sessions=1,
	};
}

int hdmirx_media_register(snps_hdmirx*rx){
	media_device_desc desc;
	if(!rx)return EINVAL;
	hdmirx_media_desc_init(rx,&desc);
	return media_device_register(&desc,&rx->media);
}

void hdmirx_media_unregister(snps_hdmirx*rx){
	if(!rx||!rx->media)return;
	media_device_unregister(rx->media);
	rx->media=NULL;
}

void hdmirx_media_signal_change(snps_hdmirx*rx,bool connected){
	media_session*session;
	hdmirx_media_session*state_ref=NULL;
	hdmirx_media_session snapshot={0};
	bool dma_error=false,report_error=false;
	if(!rx)return;
	mutex_lock_uninterruptible(&rx->control_lock);
	session=rx->media_session;
	if(session){
		media_session_get(session);
		hdmirx_media_session*state=rx->media_state;
		if(state&&!state->closing){
			state_ref=state;
			__atomic_add_fetch(&state->refs,1,__ATOMIC_ACQUIRE);
			snapshot=*state;
		}else state=NULL;
		uintn_t flags=spinlock_lock_irqsave(&rx->state_lock);
		dma_error=rx->dma_error_latched;
		if(dma_error&&state&&!state->dma_error_reported){
			state->dma_error_reported=true;
			report_error=true;
		}
		spinlock_unlock_irqrestore(&rx->state_lock,flags);
#ifdef CONFIG_SELFTEST
		if(hdmirx_signal_test_hook)
			hdmirx_signal_test_hook(hdmirx_signal_test_data);
#endif
	}
	mutex_unlock(&rx->control_lock);
#ifdef CONFIG_SELFTEST
	if(hdmirx_signal_after_unlock_test_hook)
		hdmirx_signal_after_unlock_test_hook(hdmirx_signal_after_unlock_test_data);
#endif
	if(session&&state_ref){
		if(dma_error){
			if(report_error)media_session_fail(session,EIO);
		}else if(!connected)media_session_event(session,MEDIA_EVENT_SOURCE_CHANGE,0);
		else if(snapshot.configured){
			uintn_t flags=spinlock_lock_irqsave(&rx->state_lock);
			bool changed=snapshot.width!=rx->timing.width||
				snapshot.height!=rx->timing.height||snapshot.format!=rx->pixel_format;
			uint32_t width=rx->timing.width,height=rx->timing.height;
			spinlock_unlock_irqrestore(&rx->state_lock,flags);
			if(changed)media_session_source_change(session,width,height,1);
			else media_session_event(session,MEDIA_EVENT_SOURCE_CHANGE,0);
		}
		__atomic_sub_fetch(&state_ref->refs,1,__ATOMIC_RELEASE);
		media_session_put(session);
	}else if(session)media_session_put(session);
}
