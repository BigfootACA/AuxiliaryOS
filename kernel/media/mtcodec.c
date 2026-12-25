/* SPDX-License-Identifier: LGPL-3.0-or-later */
#define TAG "mtcodec"
#include<defines.h>
#include<errno.h>
#include<stdlib.h>
#include<string.h>
#include<kernel/core/log.h>
#include<kernel/media/mtcodec.h>
#include"core-internal.h"

typedef struct mtcodec_state{
	media_device*device;
	mutex lock;
	bool encode,stateless;
	uint32_t width,height,pending_width,pending_height;
	uint8_t*input;
	size_t input_len,input_cap;
	media_job*frame_job;
	uint16_t frame_slot;
	int fault;
	bool fault_used,reconfig;
	uint64_t frames;
	uint64_t input_epoch;
}mtcodec_state;

#ifdef CONFIG_SELFTEST
static void(*mtcodec_test_frame_hook)(void);
void mtcodec_test_set_frame_hook(void(*hook)(void)){
	mtcodec_test_frame_hook=hook;
}
#endif

static const char*const mtcodec_profiles[]={"baseline",NULL};
static const char*const mtcodec_coded[]={"fwht",NULL};
static const char*const mtcodec_modifiers[]={"linear",NULL};
static const media_caps_raw mtcodec_raw[]={{.fourcc="FWHT",
	.modifiers=mtcodec_modifiers}};
static const char*const mtcodec_features[]={"lossless","deterministic",NULL};
static const char*const mtcodec_stateless_params[]={"MTCODEC_FRAME",NULL};

static const media_caps mtcodec_stateful_caps[]={
	{
		.codec="fwht",.direction="decode",.model="stateful",
		.profiles=mtcodec_profiles,.coded_formats=mtcodec_coded,
		.max_bitstream_size=MTCODEC_MAX_STREAM,.raw=mtcodec_raw,.nraw=1,
		.width={16,MTCODEC_MAX_DIMENSION,8},
		.height={16,MTCODEC_MAX_DIMENSION,8},.max_mbps=500000,
		.max_sessions = 8, .frame_slots = { 1, 16, 0 },
		.bitstream_slots = 16,
		.align={8,8,8},.features=mtcodec_features,
	},{
		.codec="fwht",.direction="encode",.model="stateful",
		.profiles=mtcodec_profiles,.coded_formats=mtcodec_coded,
		.max_bitstream_size=MTCODEC_MAX_STREAM,.raw=mtcodec_raw,.nraw=1,
		.width={16,MTCODEC_MAX_DIMENSION,8},
		.height={16,MTCODEC_MAX_DIMENSION,8},.max_mbps=500000,
		.max_sessions = 8, .frame_slots = { 1, 16, 0 },
		.bitstream_slots = 16,
		.align={8,8,8},.features=mtcodec_features,
	},
};

static const media_caps mtcodec_stateless_caps[]={
	{
		.codec="fwht",.direction="decode",.model="stateless",
		.profiles=mtcodec_profiles,.coded_formats=mtcodec_coded,
		.max_bitstream_size=MTCODEC_MAX_STREAM,.raw=mtcodec_raw,.nraw=1,
		.width={16,MTCODEC_MAX_DIMENSION,8},
		.height={16,MTCODEC_MAX_DIMENSION,8},.max_mbps=500000,
		.max_sessions = 8, .frame_slots = { 1, 16, 0 },
		.bitstream_slots = 16,
		.align={8,8,8},.features=mtcodec_features,
		.stateless_decode_modes=NULL,.stateless_start_codes=NULL,
		.stateless_params=mtcodec_stateless_params,
	},
};

static const media_device_info mtcodec_info={
	.driver="mtcodec",.bus_info="virtual",.model="FWHT test codec",
	.firmware="none",.version=1,.flags=0,
};

static void fwht_1d(int32_t*v,unsigned n){
	for(unsigned span=1;span<n;span*=2)
		for(unsigned i=0;i<n;i+=span*2)
			for(unsigned j=0;j<span;j++){
				int32_t a=v[i+j],b=v[i+j+span];
				v[i+j]=a+b;
				v[i+j+span]=a-b;
			}
}

static int mtcodec_encode(const uint8_t*raw,uint32_t width,uint32_t height,
	uint8_t*out,size_t out_size){
	size_t payload=(size_t)width*height*sizeof(int16_t);
	if(out_size<MTCODEC_HEADER_SIZE+payload)return ENOSPC;
	int16_t*coeff=(int16_t*)(out+MTCODEC_HEADER_SIZE);
	for(uint32_t y=0;y<height;y+=MTCODEC_BLOCK)
		for(uint32_t x=0;x<width;x+=MTCODEC_BLOCK){
			int32_t block[MTCODEC_BLOCK*MTCODEC_BLOCK];
			for(unsigned by=0;by<MTCODEC_BLOCK;by++)
				for(unsigned bx=0;bx<MTCODEC_BLOCK;bx++)
					block[by*MTCODEC_BLOCK+bx]=
						raw[(size_t)(y+by)*width+x+bx];
			for(unsigned row=0;row<MTCODEC_BLOCK;row++)
				fwht_1d(&block[row*MTCODEC_BLOCK],MTCODEC_BLOCK);
			for(unsigned column=0;column<MTCODEC_BLOCK;column++){
				int32_t values[MTCODEC_BLOCK];
				for(unsigned row=0;row<MTCODEC_BLOCK;row++)
					values[row]=block[row*MTCODEC_BLOCK+column];
				fwht_1d(values,MTCODEC_BLOCK);
				for(unsigned row=0;row<MTCODEC_BLOCK;row++)
					block[row*MTCODEC_BLOCK+column]=values[row];
			}
			for(unsigned i=0;i<MTCODEC_BLOCK*MTCODEC_BLOCK;i++){
				int32_t value=block[i];
				if(value>INT16_MAX)value=INT16_MAX;
				if(value<INT16_MIN)value=INT16_MIN;
				*coeff++=(int16_t)value;
			}
		}
	mtcodec_frame_header header={
		.magic=MTCODEC_MAGIC,.version=MTCODEC_VERSION,
		.header_size=sizeof(header),.width=width,.height=height,
		.payload_size=payload,.checksum=mtcodec_checksum(coeff-payload/
			sizeof(int16_t),payload),.flags=1,
	};
	memcpy(out,&header,sizeof(header));
	return 0;
}

static int mtcodec_decode(const int16_t*coeff,uint32_t width,uint32_t height,
	uint8_t*raw,size_t raw_size){
	size_t pixels=(size_t)width*height;
	if(raw_size<pixels)return ENOSPC;
	for(uint32_t y=0;y<height;y+=MTCODEC_BLOCK)
		for(uint32_t x=0;x<width;x+=MTCODEC_BLOCK){
			int32_t block[MTCODEC_BLOCK*MTCODEC_BLOCK];
			for(unsigned i=0;i<MTCODEC_BLOCK*MTCODEC_BLOCK;i++)
				block[i]=*coeff++;
			for(unsigned row=0;row<MTCODEC_BLOCK;row++)
				fwht_1d(&block[row*MTCODEC_BLOCK],MTCODEC_BLOCK);
			for(unsigned column=0;column<MTCODEC_BLOCK;column++){
				int32_t values[MTCODEC_BLOCK];
				for(unsigned row=0;row<MTCODEC_BLOCK;row++)
					values[row]=block[row*MTCODEC_BLOCK+column];
				fwht_1d(values,MTCODEC_BLOCK);
				for(unsigned row=0;row<MTCODEC_BLOCK;row++)
					block[row*MTCODEC_BLOCK+column]=values[row];
			}
			for(unsigned by=0;by<MTCODEC_BLOCK;by++)
				for(unsigned bx=0;bx<MTCODEC_BLOCK;bx++){
					int32_t value=block[by*MTCODEC_BLOCK+bx];
					value=(value+(value>=0?32:-32))/64;
					if(value<0)value=0;
					if(value>255)value=255;
					raw[(size_t)(y+by)*width+x+bx]=(uint8_t)value;
				}
		}
	return 0;
}

static bool mtcodec_dimensions(uint32_t width,uint32_t height){
	return width>=16&&width<=MTCODEC_MAX_DIMENSION&&
		height>=16&&height<=MTCODEC_MAX_DIMENSION&&
		!(width%MTCODEC_BLOCK)&&!(height%MTCODEC_BLOCK)&&
		mtcodec_stream_size_valid(width,height);
}

static int mtcodec_fault_name(const char*name){
	if(!name)return 0;
	if(!strcmp(name,"firmware-crash"))return ESHUTDOWN;
	if(!strcmp(name,"timeout"))return ETIMEDOUT;
	if(!strcmp(name,"bitstream"))return EBADMSG;
	if(!strcmp(name,"iommu"))return EFAULT;
	return 0;
}

static int mtcodec_configure(media_session*session,ipcbus_view config,
	media_format*out){
	mtcodec_state*state=media_session_priv(session);
	if(!state){
		state=zalloc(sizeof(*state));
		if(!state)return ENOMEM;
		state->device=media_session_device(session);
		state->encode=!strcmp(media_session_direction(session),"encode");
		state->stateless=!strcmp(state->device->desc.name,
			"mtcodec-stateless0");
		mutex_init(&state->lock,"mtcodec-state");
		media_session_set_priv(session,state);
	}
	mutex_lock_uninterruptible(&state->lock);
	int64_t width=64,height=64,fault=0;
	ipcbus_view w=ipcbus_view_get(config,"width");
	ipcbus_view h=ipcbus_view_get(config,"height");
	if(w.at&&!ipcbus_view_int(w,&width)){
		mutex_unlock(&state->lock);
		return EINVAL;
	}
	if(h.at&&!ipcbus_view_int(h,&height)){
		mutex_unlock(&state->lock);
		return EINVAL;
	}
	const char*fault_name=ipcbus_view_string(ipcbus_view_get(config,"fault"),
		NULL);
	ipcbus_view fault_value=ipcbus_view_get(config,"fault");
	if(fault_value.at&&!ipcbus_view_string(fault_value,NULL)&&
	   !state->fault_used&&ipcbus_view_int(fault_value,&fault))
		state->fault=(int)fault;
	else if(!state->fault_used)state->fault=mtcodec_fault_name(fault_name);
	if(state->reconfig){
		width=state->pending_width;
		height=state->pending_height;
		state->reconfig=false;
	}
	if(!mtcodec_dimensions((uint32_t)width,(uint32_t)height)){
		mutex_unlock(&state->lock);
		return EINVAL;
	}
	state->width=(uint32_t)width;
	state->height=(uint32_t)height;
	media_format format={.width=state->width,.height=state->height,
		.coded_min_buffers=1,.raw_min_buffers=1,
		.coded_format="fwht",.raw_fourcc="FWHT"};
	mutex_unlock(&state->lock);
	media_device_recover(state->device);
	*out=format;
	return 0;
}

static int mtcodec_reserve(mtcodec_state*state,size_t need){
	if(need>MTCODEC_MAX_STREAM)return E2BIG;
	if(need<=state->input_cap)return 0;
	size_t capacity=state->input_cap?:4096;
	while(capacity<need)capacity*=2;
	uint8_t*next=realloc(state->input,capacity);
	if(!next)return ENOMEM;
	state->input=next;
	state->input_cap=capacity;
	return 0;
}

static int mtcodec_append(mtcodec_state*state,const void*data,size_t size){
	int r=mtcodec_reserve(state,state->input_len+size);
	if(r)return r;
	memcpy(state->input+state->input_len,data,size);
	state->input_len+=size;
	return 0;
}

static int mtcodec_frame_out(media_job*job,uint16_t slot,uint32_t width,
	uint32_t height,const int16_t*coeff){
	uint64_t slot_size=0;
	void*address=NULL;
	int r=media_job_slot_size(job,slot,&slot_size);
	if(!r)r=media_job_slot_map(job,slot,true,&address);
	if(!r)r=mtcodec_decode(coeff,width,height,address,(size_t)slot_size);
	return r;
}

static int mtcodec_try_decode(media_session*session,mtcodec_state*state){
	for(unsigned frames=0;frames<8;frames++){
		mtcodec_frame_header header;
		media_job*job=NULL;
		uint16_t slot=0;
		uint64_t epoch=0;
		size_t total=0;
		mutex_lock_uninterruptible(&state->lock);
		if(state->input_len<MTCODEC_HEADER_SIZE){
			mutex_unlock(&state->lock);
			return 0;
		}
		memcpy(&header,state->input,sizeof(header));
		if(header.magic!=MTCODEC_MAGIC||header.version!=MTCODEC_VERSION||
		   header.header_size!=sizeof(header)||
		   !mtcodec_dimensions(header.width,header.height)||
		   header.payload_size!=mtcodec_payload_size(header.width,
			header.height)||
		   header.payload_size>MTCODEC_MAX_STREAM-MTCODEC_HEADER_SIZE){
			state->input_len=0;
			mutex_unlock(&state->lock);
			return EBADMSG;
		}
		total=MTCODEC_HEADER_SIZE+header.payload_size;
		if(state->input_len<total){
			mutex_unlock(&state->lock);
			return 0;
		}
		const uint8_t*payload=state->input+MTCODEC_HEADER_SIZE;
		if(mtcodec_checksum(payload,header.payload_size)!=header.checksum){
			state->input_len=0;
			mutex_unlock(&state->lock);
			return EBADMSG;
		}
		if(header.width!=state->width||header.height!=state->height){
			state->pending_width=header.width;
			state->pending_height=header.height;
			state->reconfig=true;
			if(state->frame_job){
				job=state->frame_job;
				state->frame_job=NULL;
			}
			mutex_unlock(&state->lock);
			if(job)media_job_complete(job,-ESTALE,0,0,
				AUX_MEDIA_SLOT_NONE,0,0);
			int r=media_session_source_change(session,header.width,
				header.height,1);
			return r;
		}
		if(!state->frame_job){
			mutex_unlock(&state->lock);
			return 0;
		}
		job=state->frame_job;
		state->frame_job=NULL;
		slot=state->frame_slot;
		epoch=state->input_epoch;
		mutex_unlock(&state->lock);
#ifdef CONFIG_SELFTEST
		if(mtcodec_test_frame_hook)mtcodec_test_frame_hook();
#endif
		int r=mtcodec_frame_out(job,slot,header.width,header.height,
			(const int16_t*)payload);
		mutex_lock_uninterruptible(&state->lock);
		if(state->input_epoch==epoch&&state->input_len>=total){
			state->input_len-=total;
			memmove(state->input,state->input+total,state->input_len);
		}
		uint32_t number=0;
		if(!r)number=(uint32_t)++state->frames;
		mutex_unlock(&state->lock);
		if(r)media_job_complete(job,-r,0,job->sqe.pts,
			AUX_MEDIA_SLOT_NONE,0,0);
		else media_job_complete(job,0,AUX_CQE_FRAME,job->sqe.pts,slot,0,
			number);
		return r;
	}
	return 0;
}

static int mtcodec_stateful_decode(media_session*session,mtcodec_state*state,
	media_job*job){
	uint16_t slot=job->sqe.slots[0];
	uint64_t slot_size=0;
	void*address=NULL;
	int r=media_job_slot_size(job,slot,&slot_size);
	if(!r)r=media_job_slot_map(job,slot,false,&address);
	size_t size=job->sqe.bytes?:slot_size;
	if(!r&&(size>slot_size||!size))r=EINVAL;
	if(!r){
		mutex_lock_uninterruptible(&state->lock);
		r=mtcodec_append(state,address,size);
		mutex_unlock(&state->lock);
	}
	if(!r)r=mtcodec_try_decode(session,state);
	if(r){
		media_job*frame=NULL;
		mutex_lock_uninterruptible(&state->lock);
		if(state->frame_job){
			frame=state->frame_job;
			state->frame_job=NULL;
		}
		mutex_unlock(&state->lock);
		if(frame)media_job_complete(frame,-r,0,frame->sqe.pts,
			AUX_MEDIA_SLOT_NONE,0,0);
	}
	media_job_complete(job,-r,0,job->sqe.pts,AUX_MEDIA_SLOT_NONE,0,0);
	return 0;
}

static int mtcodec_give_frame(media_session*session,mtcodec_state*state,
	media_job*job){
	mutex_lock_uninterruptible(&state->lock);
	if(state->frame_job){
		mutex_unlock(&state->lock);
		return EBUSY;
	}
	state->frame_job=job;
	state->frame_slot=job->sqe.slots[0];
	mutex_unlock(&state->lock);
	int r=mtcodec_try_decode(session,state);
	if(r){
		bool owned=false;
		mutex_lock_uninterruptible(&state->lock);
		if(state->frame_job==job){
			state->frame_job=NULL;
			owned=true;
		}
		mutex_unlock(&state->lock);
		if(owned)media_job_complete(job,-r,0,job->sqe.pts,
			AUX_MEDIA_SLOT_NONE,0,0);
	}
	return 0;
}

static int mtcodec_encode_job(media_session*session,mtcodec_state*state,
	media_job*job){
	(void)session;
	uint16_t raw_slot=job->sqe.slots[0],dst_slot=job->sqe.slots[1];
	uint64_t raw_size=0,dst_size=0;
	void*raw=NULL,*dst=NULL;
	int r=media_job_slot_size(job,raw_slot,&raw_size);
	if(!r)r=media_job_slot_size(job,dst_slot,&dst_size);
	if(!r)r=media_job_slot_map(job,raw_slot,false,&raw);
	if(!r)r=media_job_slot_map(job,dst_slot,true,&dst);
	mutex_lock_uninterruptible(&state->lock);
	uint32_t width=state->width,height=state->height;
	mutex_unlock(&state->lock);
	size_t pixels=(size_t)width*height;
	size_t required=MTCODEC_HEADER_SIZE+pixels*sizeof(int16_t);
	if(!r&&raw_size<pixels)r=EINVAL;
	if(!r&&dst_size<required){
		media_job_complete(job,-ENOSPC,0,job->sqe.pts,AUX_MEDIA_SLOT_NONE,
			0,(uint32_t)required);
		return 0;
	}
	if(!r)r=mtcodec_encode(raw,width,height,dst,dst_size);
	if(r)media_job_complete(job,-r,0,job->sqe.pts,AUX_MEDIA_SLOT_NONE,0,0);
	else media_job_complete(job,0,AUX_CQE_KEYFRAME,job->sqe.pts,dst_slot,
		0,(uint32_t)required);
	return 0;
}

static int mtcodec_stateless_decode(media_session*session,mtcodec_state*state,
	media_job*job){
	(void)session;
	const mtcodec_frame_params*params=media_job_param(job,NULL);
	size_t size=0;
	params=media_job_param(job,&size);
	if(!params||size!=sizeof(*params))goto invalid;
	mtcodec_frame_params p;
	memcpy(&p,params,sizeof(p));
	if(p.magic!=MTCODEC_PARAM_MAGIC||p.type!=MTCODEC_PARAM_FRAME||
	   p.size!=sizeof(p)||p.version!=MTCODEC_PARAM_VERSION||
	   job->sqe.nr_slots<2||
	   p.destination_slot!=job->sqe.slots[1]||
	   p.destination_slot==p.reference_slot||
	   !mtcodec_dimensions(p.width,p.height)||
	   p.payload_size!=mtcodec_payload_size(p.width,p.height)||
	   p.payload_size>MTCODEC_MAX_STREAM)goto invalid;
	if(p.reference_slot!=AUX_MEDIA_SLOT_NONE&&
	   (job->sqe.nr_slots<3||p.reference_slot!=job->sqe.slots[2]))goto invalid;
	uint16_t src_slot=job->sqe.slots[0],dst_slot=p.destination_slot;
	uint64_t src_size=0,dst_size=0;
	void*src=NULL,*dst=NULL;
	int r=media_job_slot_size(job,src_slot,&src_size);
	if(!r)r=media_job_slot_size(job,dst_slot,&dst_size);
	size_t bytes=job->sqe.bytes?:src_size;
	if(!r&&(bytes<p.payload_size||bytes>src_size))r=EINVAL;
	if(!r)r=media_job_slot_map(job,src_slot,false,&src);
	if(!r)r=media_job_slot_map(job,dst_slot,true,&dst);
	if(!r&&mtcodec_checksum(src,p.payload_size)!=p.checksum)r=EBADMSG;
	if(!r)r=mtcodec_decode(src,p.width,p.height,dst,(size_t)dst_size);
	if(r)media_job_complete(job,-r,0,job->sqe.pts,AUX_MEDIA_SLOT_NONE,0,0);
	else{
		mutex_lock_uninterruptible(&state->lock);
		uint32_t number=(uint32_t)++state->frames;
		mutex_unlock(&state->lock);
		media_job_complete(job,0,AUX_CQE_FRAME,job->sqe.pts,dst_slot,
			(uint16_t)p.frame_id,number);
	}
	return 0;
invalid:
	media_job_complete(job,-EINVAL,0,job->sqe.pts,AUX_MEDIA_SLOT_NONE,0,0);
	return 0;
}

static int mtcodec_trigger_fault(media_session*session,mtcodec_state*state){
	mutex_lock_uninterruptible(&state->lock);
	int error=state->fault;
	if(error){
		state->fault=0;
		state->fault_used=true;
	}
	mutex_unlock(&state->lock);
	if(!error)return 0;
	media_device_fail(state->device,error);
	media_session_fail(session,error);
	return error;
}

static int mtcodec_submit(media_session*session,media_job*job){
	mtcodec_state*state=media_session_priv(session);
	if(!state)return ENOSYS;
	int fault=mtcodec_trigger_fault(session,state);
	if(fault)return fault;
	if(job->sqe.opcode==AUX_MEDIA_OP_DECODE){
		if(state->stateless)return mtcodec_stateless_decode(session,state,job);
		return mtcodec_stateful_decode(session,state,job);
	}
	if(job->sqe.opcode==AUX_MEDIA_OP_GIVE_FRAME)
		return mtcodec_give_frame(session,state,job);
	if(job->sqe.opcode==AUX_MEDIA_OP_ENCODE)
		return mtcodec_encode_job(session,state,job);
	return EINVAL;
}

static void mtcodec_flush(media_session*session){
	mtcodec_state*state=media_session_priv(session);
	if(!state)return;
	mutex_lock_uninterruptible(&state->lock);
	media_job*job=state->frame_job;
	state->frame_job=NULL;
	state->input_len=0;
	state->input_epoch++;
	mutex_unlock(&state->lock);
	if(job)media_job_complete(job,-ECANCELED,0,job->sqe.pts,
		AUX_MEDIA_SLOT_NONE,0,0);
}

static void mtcodec_close(media_session*session){
	mtcodec_state*state=media_session_priv(session);
	if(!state)return;
	mtcodec_flush(session);
	media_session_set_priv(session,NULL);
	free(state->input);
	free(state);
}

static const media_device_ops mtcodec_stateful_ops={
	.configure=mtcodec_configure,.submit=mtcodec_submit,
	.flush=mtcodec_flush,.close=mtcodec_close,
};

static const media_device_ops mtcodec_stateless_ops={
	.configure=mtcodec_configure,.submit=mtcodec_submit,
	.flush=mtcodec_flush,.close=mtcodec_close,
};

static const media_device_desc mtcodec_stateful_desc={
	.name="mtcodec-stateful0",.info=&mtcodec_info,
	.caps=mtcodec_stateful_caps,.ncaps=ARRAY_SIZE(mtcodec_stateful_caps),
	.ops=&mtcodec_stateful_ops,.max_sessions=8,
};

static const media_device_desc mtcodec_stateless_desc={
	.name="mtcodec-stateless0",.info=&mtcodec_info,
	.caps=mtcodec_stateless_caps,.ncaps=ARRAY_SIZE(mtcodec_stateless_caps),
	.ops=&mtcodec_stateless_ops,.max_sessions=8,
};

int mtcodec_media_init(void){
	static bool done;
	static bool initializing;
	static media_device*stateful,*stateless;
	if(done)return 0;
	if(initializing)return 0;
	initializing=true;
	int r=media_device_register(&mtcodec_stateful_desc,&stateful);
	if(!r)r=media_device_register(&mtcodec_stateless_desc,&stateless);
	if(r){
		if(stateful)media_device_unregister(stateful);
		if(stateless)media_device_unregister(stateless);
		/* A retry unregisters only what it registered itself. */
		stateful=stateless=NULL;
		initializing=false;
		return r;
	}
	done=true;
	initializing=false;
	return 0;
}
