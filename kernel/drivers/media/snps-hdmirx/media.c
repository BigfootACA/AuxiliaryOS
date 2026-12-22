/* SPDX-License-Identifier: GPL-2.0-or-later */
#include"snps-hdmirx.h"

/*
 * Lock order is session->lock, control_lock, state_lock, reg_lock.
 * Pin the session under control_lock and publish from the worker after
 * dropping it. An error claim and Configure both run under session->lock.
 */

typedef struct hdmirx_media_session{
	uint32_t width,height;
	unsigned format;
	uint64_t sequence,generation;
}hdmirx_media_session;

static const char*const hdmirx_profiles[]={"hdmi",NULL};
static const char*const hdmirx_coded[]={"raw",NULL};
static const char*const hdmirx_modifiers[]={"linear",NULL};
static const media_caps_raw hdmirx_raw[]={
	{.fourcc="BG24",.modifiers=hdmirx_modifiers},
	{.fourcc="NV16",.modifiers=hdmirx_modifiers},
	{.fourcc="NV24",.modifiers=hdmirx_modifiers},
	{.fourcc="NV12",.modifiers=hdmirx_modifiers},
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
		.bitstream_slots=0,.align={1,1,1},.features=hdmirx_features,
	},
};

static const media_device_info hdmirx_info={
	.driver="snps-hdmirx",.bus_info="platform",.model="Synopsys HDMI receiver",
	.firmware="none",.version=1,.flags=0,
};

static const char*hdmirx_fourcc(unsigned format){
	switch(format){
		case HDMIRX_PIXEL_FORMAT_RGB888:return "BG24";
		case HDMIRX_PIXEL_FORMAT_YUV422:return "NV16";
		case HDMIRX_PIXEL_FORMAT_YUV444:return "NV24";
		case HDMIRX_PIXEL_FORMAT_YUV420:return "NV12";
		default:return NULL;
	}
}

static bool hdmirx_fourcc_name_valid(const char*name){
	return name&&(!strcmp(name,"BG24")||!strcmp(name,"NV16")||
		!strcmp(name,"NV24")||!strcmp(name,"NV12"));
}

static int hdmirx_media_configure(media_session*session,ipcbus_view config,
	media_format*out){
	snps_hdmirx*rx=media_device_priv(media_session_device(session));
	hdmirx_media_session*state=media_session_priv(session);
	hdmirx_edid edid={0};
	hdmirx_timing timing;
	unsigned format;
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
	ipcbus_view requested=ipcbus_view_get(config,"format");
	const char*format_name=ipcbus_view_string(requested,NULL);
	if(requested.at&&!hdmirx_fourcc_name_valid(format_name))return EINVAL;
	if((r=mutex_lock(&rx->control_lock))!=0)return r;
	uintn_t flags=spinlock_lock_irqsave(&rx->state_lock);
#ifdef CONFIG_SELFTEST
	hdmirx_state_lock_test_probe(rx);
#endif
	timing=rx->timing;
	format=rx->pixel_format;
	uint64_t dma_errors=rx->dma_errors;
	bool pending=rx->dma_error_latched&&!rx->dma_error_reported;
	bool streaming=rx->streaming;
	bool ready=rx->ready&&!rx->removing&&rx->power_present&&rx->plugged&&
		rx->signal_locked;
	spinlock_unlock_irqrestore(&rx->state_lock,flags);
	ipcbus_view width_view=ipcbus_view_get(config,"width");
	ipcbus_view height_view=ipcbus_view_get(config,"height");
	if(pending)r=EAGAIN;
	else if(!ready||!timing.width||!timing.height)r=ENOLINK;
	else if(!hdmirx_fourcc(format))r=ENOTSUP;
	else if(requested.at&&(!format_name||
		strcmp(format_name,hdmirx_fourcc(format))))r=EINVAL;
	else if((width_view.at&&(!ipcbus_view_int(width_view,&width)||
		width!=(int64_t)timing.width))||
		(height_view.at&&(!ipcbus_view_int(height_view,&height)||
		height!=(int64_t)timing.height)))r=EINVAL;
	else if(edid.blocks&&(rx->edid_blocks!=edid.blocks||
		memcmp(rx->edid,edid.data,edid.blocks*HDMIRX_EDID_BLOCK_SIZE))){
		r=streaming?EBUSY:hdmirx_set_edid_locked(rx,&edid);
	}
	flags=spinlock_lock_irqsave(&rx->state_lock);
	if(!r&&dma_errors!=rx->dma_errors)r=EAGAIN;
	if(!r&&!rx->signal_locked)r=ENOLINK;
	if(!r){
		state->sequence=rx->sequence;
		state->generation=rx->stream_generation;
		state->width=timing.width;
		state->height=timing.height;
		state->format=format;
		rx->dma_error_latched=false;
		rx->dma_error_reported=false;
		rx->media_session=session;
	}else if(r==ENOLINK){
		/* Keep the session attached while the source is absent. */
		if(rx->media_session&&rx->media_session!=session)r=EBUSY;
		else{
			rx->media_session=session;
			state->sequence=rx->sequence;
			state->generation=rx->stream_generation;
			state->width=0;
			state->height=0;
			state->format=rx->pixel_format;
		}
	}
	spinlock_unlock_irqrestore(&rx->state_lock,flags);
	mutex_unlock(&rx->control_lock);
	if(r)return r;
	*out=(media_format){.width=timing.width,.height=timing.height,
		.coded_min_buffers=0,.raw_min_buffers=1,.coded_format="raw",
		.raw_fourcc=hdmirx_fourcc(format)};
	return 0;
}

/* How often one CAPTURE copies a frame that the receiver may write meanwhile. */
#define HDMIRX_COPY_TRIES 3U

static bool hdmirx_frame_available(snps_hdmirx*rx,uint64_t sequence){
	uintn_t flags=spinlock_lock_irqsave(&rx->state_lock);
	bool ready=!rx->streaming||(rx->completed_valid&&rx->sequence>sequence);
	spinlock_unlock_irqrestore(&rx->state_lock,flags);
	return ready;
}

typedef struct hdmirx_error{
	snps_hdmirx*rx;
	uint64_t sequence;
}hdmirx_error;

/* Called with the media session lock held, just like Configure. */
static bool hdmirx_claim_error(void*data){
	hdmirx_error*error=data;
	snps_hdmirx*rx=error->rx;
	uintn_t flags=spinlock_lock_irqsave(&rx->state_lock);
	bool pending=rx->dma_error_latched&&!rx->dma_error_reported&&
		rx->dma_errors==error->sequence;
	if(pending)rx->dma_error_reported=true;
	spinlock_unlock_irqrestore(&rx->state_lock,flags);
	return pending;
}

static void hdmirx_report_error(snps_hdmirx*rx,media_session*session,
	uint64_t sequence){
	hdmirx_error error={rx,sequence};
	media_session_fail_if(session,EIO,hdmirx_claim_error,&error);
}

static int hdmirx_media_submit(media_session*session,media_job*job){
	snps_hdmirx*rx=media_device_priv(media_session_device(session));
	hdmirx_media_session*state=media_session_priv(session);
	const aux_media_sqe*sqe=media_job_sqe(job);
	uint64_t sequence;
	unsigned index,stride,stride_uv,uv_offset,width,height,format;
	uint64_t timestamp;
	uint8_t*source;
	void*destination=NULL;
	uint64_t size;
	size_t tight_size;
	uint32_t dropped;
	unsigned tries=0;
	int r;
	if(!rx||!state||!sqe||sqe->opcode!=AUX_MEDIA_OP_CAPTURE||
		sqe->nr_slots!=1||sqe->slots[0]==AUX_MEDIA_SLOT_NONE)return EINVAL;
	if((r=mutex_lock(&rx->control_lock))!=0)return r;
	uintn_t flags=spinlock_lock_irqsave(&rx->state_lock);
	bool owner=rx->stream_owner==session;
	bool matched=state->width==rx->timing.width&&
		state->height==rx->timing.height&&state->format==rx->pixel_format&&
		hdmirx_fourcc(rx->pixel_format)!=NULL;
	uint64_t error=rx->dma_error_latched?rx->dma_errors:0;
	sequence=rx->sequence;
	spinlock_unlock_irqrestore(&rx->state_lock,flags);
	if(error)r=EIO;
	else if(!matched)r=ENOLINK;
	else if(!owner){
		r=hdmirx_start_stream_locked(rx,session);
		if(!r){
			flags=spinlock_lock_irqsave(&rx->state_lock);
			state->generation=rx->stream_generation;
			state->sequence=sequence;
			spinlock_unlock_irqrestore(&rx->state_lock,flags);
		}
	}else r=0;
	flags=spinlock_lock_irqsave(&rx->state_lock);
	if(r==EIO&&rx->dma_error_latched)error=rx->dma_errors;
	sequence=state->sequence;
	spinlock_unlock_irqrestore(&rx->state_lock,flags);
	mutex_unlock(&rx->control_lock);
	if(r){
		if(error)hdmirx_report_error(rx,session,error);
		return r;
	}
again:
	dropped=0;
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
			width=rx->timing.width;
			height=rx->timing.height;
			stride=rx->stride_y;
			stride_uv=rx->stride_uv;
			uv_offset=rx->uv_offset;
			format=rx->pixel_format;
			timestamp=rx->frame_timestamp_ms;
			source=(uint8_t*)rx->capture+(size_t)index*HDMIRX_MAX_FRAME_SIZE;
			spinlock_unlock_irqrestore(&rx->state_lock,flags);
			if(dropped)media_session_event(session,MEDIA_EVENT_FRAME_DROPPED,
				dropped);
			break;
		}
		error=rx->dma_error_latched?rx->dma_errors:0;
		bool streaming=rx->streaming;
		spinlock_unlock_irqrestore(&rx->state_lock,flags);
		if(error){
			hdmirx_report_error(rx,session,error);
			return EIO;
		}
		if(!streaming)return ENOLINK;
		if((r=wait_event_timeout(&rx->event_wait,
			hdmirx_frame_available(rx,sequence),100))!=0&&r!=ETIMEDOUT)
			return r;
	}
	if((r=media_job_slot_size(job,sqe->slots[0],&size))!=0)return r;
	size_t pitch,uv_pitch,uv_rows;
	if(format==HDMIRX_PIXEL_FORMAT_RGB888){
		pitch=(size_t)width*3U;
		uv_pitch=uv_rows=0;
		tight_size=pitch*height;
	}else{
		pitch=width;
		uv_pitch=format==HDMIRX_PIXEL_FORMAT_YUV444?
			(size_t)width*2U:width;
		uv_rows=format==HDMIRX_PIXEL_FORMAT_YUV420?
			(height+1U)/2U:height;
		tight_size=pitch*height+uv_pitch*uv_rows;
	}
	if(size<tight_size)return ENOSPC;
	if(!destination&&(r=media_job_slot_map(job,sqe->slots[0],true,&destination))!=0)
		return r;
	for(unsigned row=0;row<height;row++)
		memcpy((uint8_t*)destination+row*pitch,source+row*stride,pitch);
	if(format!=HDMIRX_PIXEL_FORMAT_RGB888)
		for(unsigned row=0;row<uv_rows;row++)
			memcpy((uint8_t*)destination+pitch*height+row*uv_pitch,
				source+uv_offset+(size_t)row*stride_uv,uv_pitch);
	hdmirx_copy_test_probe(rx);
	flags=spinlock_lock_irqsave(&rx->state_lock);
	bool same_stream=rx->completed_valid&&rx->streaming&&
		rx->stream_owner==session&&rx->stream_generation==state->generation;
	bool still_current=same_stream&&rx->sequence==sequence&&
		rx->completed_buffer==index;
	if(same_stream&&!still_current)rx->dropped_frames++;
	spinlock_unlock_irqrestore(&rx->state_lock,flags);
	if(!still_current){
		if(!same_stream)return EAGAIN;
		/* A newer frame came: the one copied may be half overwritten. */
		media_session_event(session,MEDIA_EVENT_FRAME_DROPPED,1);
		if(++tries<HDMIRX_COPY_TRIES)goto again;
		return EAGAIN;
	}
	media_job_complete(job,0,AUX_CQE_FRAME|AUX_CQE_REQUEST_DONE,
		timestamp,sqe->slots[0],(uint16_t)sequence,(uint32_t)tight_size);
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
	if(!rx)return;
	hdmirx_media_flush(session);
	mutex_lock_uninterruptible(&rx->control_lock);
	if(rx->media_session==session){
		uintn_t flags=spinlock_lock_irqsave(&rx->state_lock);
		rx->dma_error_latched=false;
		rx->dma_error_reported=false;
		spinlock_unlock_irqrestore(&rx->state_lock,flags);
		rx->media_session=NULL;
	}
	hdmirx_media_session*state=media_session_priv(session);
	media_session_set_priv(session,NULL);
	mutex_unlock(&rx->control_lock);
	free(state);
}

static const media_device_ops hdmirx_media_ops={
	.configure=hdmirx_media_configure,.submit=hdmirx_media_submit,
	.flush=hdmirx_media_flush,.close=hdmirx_media_close,
};

static void hdmirx_media_desc_init(snps_hdmirx*rx,media_device_desc*desc){
	*desc=(media_device_desc){
		.name=rx->name,.info=&hdmirx_info,.caps=hdmirx_caps,
		.ncaps=ARRAY_SIZE(hdmirx_caps),.ops=&hdmirx_media_ops,
		.priv=rx,.max_sessions=1,.create_mode=0600,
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

void hdmirx_media_signal_change(snps_hdmirx*rx,media_session*session,
	bool connected,uint64_t dma_error){
	if(dma_error){
		hdmirx_report_error(rx,session,dma_error);
		return;
	}
	mutex_lock_uninterruptible(&rx->control_lock);
	hdmirx_media_session*state=rx->media_session==session?
		media_session_priv(session):NULL;
	uintn_t flags=spinlock_lock_irqsave(&rx->state_lock);
	uint32_t width=rx->signal_locked?rx->timing.width:0;
	uint32_t height=rx->signal_locked?rx->timing.height:0;
	bool changed=state&&(width!=state->width||height!=state->height||
		state->format!=rx->pixel_format||!hdmirx_fourcc(rx->pixel_format));
	spinlock_unlock_irqrestore(&rx->state_lock,flags);
	mutex_unlock(&rx->control_lock);
	if(connected&&changed&&width&&height&&
		!media_session_source_change(session,width,height,1))return;
	media_session_event(session,MEDIA_EVENT_SOURCE_CHANGE,0);
}
