// SPDX-License-Identifier: GPL-2.0-only
#include<defines.h>
#include<errno.h>
#include<string.h>
#include"vcodec-internal.h"
#include"hfi-gen1.h"

/* Fixed part of each message (venus hfi_msgs.h), whether it has a session header, where its error is. */
static const struct{uint32_t type;uint16_t min;bool session;uint8_t error;}msgs[]={
	{HFI1_MSG_SYS_INIT,16,false,8},
	{HFI1_MSG_SYS_PC_PREP,12,false,8},
	{HFI1_MSG_SYS_RELEASE_RESOURCE,16,false,12},
	{HFI1_MSG_SYS_DEBUG,24,false,0},
	{HFI1_MSG_SYS_SESSION_INIT,20,true,12},
	{HFI1_MSG_SYS_SESSION_END,16,true,12},
	{HFI1_MSG_SYS_IDLE,8,false,0},
	{HFI1_MSG_SYS_COV,20,false,0},
	{HFI1_MSG_SYS_PROPERTY_INFO,16,false,0},
	{HFI1_MSG_EVENT_NOTIFY,24,true,0},
	{HFI1_MSG_SESSION_GET_SEQUENCE_HEADER,24,true,12},
	{HFI1_MSG_SYS_PING_ACK,12,false,0},
	{HFI1_MSG_SYS_SESSION_ABORT,16,true,12},
	{HFI1_MSG_SESSION_LOAD_RESOURCES,16,true,12},
	{HFI1_MSG_SESSION_START,16,true,12},
	{HFI1_MSG_SESSION_STOP,16,true,12},
	{HFI1_MSG_SESSION_SUSPEND,16,true,12},
	{HFI1_MSG_SESSION_RESUME,16,true,12},
	{HFI1_MSG_SESSION_FLUSH,20,true,12},
	{HFI1_MSG_SESSION_EMPTY_BUFFER,36,true,12},
	/* The compressed (encoder) form is the shorter one; the decoder's plane 0 has 100 bytes. */
	{HFI1_MSG_SESSION_FILL_BUFFER,72,true,0},
	{HFI1_MSG_SESSION_PROPERTY_INFO,20,true,0},
	{HFI1_MSG_SESSION_RELEASE_RESOURCES,16,true,12},
	{HFI1_MSG_SESSION_PARSE_SEQUENCE_HEADER,20,true,12},
	{HFI1_MSG_SESSION_RELEASE_BUFFERS,20,true,12},
};

/* Commands: fixed size, whether a session header leads, and the message that answers. */
static const struct{uint32_t type;uint16_t min;bool session;uint32_t answer;}cmds[]={
	{HFI1_CMD_SYS_INIT,12,false,HFI1_MSG_SYS_INIT},
	{HFI1_CMD_SYS_PC_PREP,8,false,HFI1_MSG_SYS_PC_PREP},
	{HFI1_CMD_SYS_SET_RESOURCE,16,false,0},
	{HFI1_CMD_SYS_RELEASE_RESOURCE,16,false,HFI1_MSG_SYS_RELEASE_RESOURCE},
	{HFI1_CMD_SYS_SET_PROPERTY,16,false,0},
	{HFI1_CMD_SYS_GET_PROPERTY,16,false,HFI1_MSG_SYS_PROPERTY_INFO},
	{HFI1_CMD_SYS_SESSION_INIT,20,true,HFI1_MSG_SYS_SESSION_INIT},
	{HFI1_CMD_SYS_SESSION_END,12,true,HFI1_MSG_SYS_SESSION_END},
	{HFI1_CMD_SYS_SESSION_ABORT,12,true,HFI1_MSG_SYS_SESSION_ABORT},
	{HFI1_CMD_SYS_PING,12,false,HFI1_MSG_SYS_PING_ACK},
	{HFI1_CMD_SESSION_SET_PROPERTY,20,true,0},
	{HFI1_CMD_SESSION_SET_BUFFERS,32,true,0},
	{HFI1_CMD_SESSION_LOAD_RESOURCES,12,true,HFI1_MSG_SESSION_LOAD_RESOURCES},
	{HFI1_CMD_SESSION_START,12,true,HFI1_MSG_SESSION_START},
	{HFI1_CMD_SESSION_STOP,12,true,HFI1_MSG_SESSION_STOP},
	{HFI1_CMD_SESSION_EMPTY_BUFFER,60,true,HFI1_MSG_SESSION_EMPTY_BUFFER},
	{HFI1_CMD_SESSION_FILL_BUFFER,44,true,HFI1_MSG_SESSION_FILL_BUFFER},
	{HFI1_CMD_SESSION_FLUSH,16,true,HFI1_MSG_SESSION_FLUSH},
	{HFI1_CMD_SESSION_GET_PROPERTY,20,true,HFI1_MSG_SESSION_PROPERTY_INFO},
	{HFI1_CMD_SESSION_RELEASE_BUFFERS,32,true,HFI1_MSG_SESSION_RELEASE_BUFFERS},
	{HFI1_CMD_SESSION_RELEASE_RESOURCES,12,true,HFI1_MSG_SESSION_RELEASE_RESOURCES},
	{HFI1_CMD_SESSION_CONTINUE,12,true,0},
};

static int msg_index(uint32_t type){
	for(size_t i=0;i<ARRAY_SIZE(msgs);i++)if(msgs[i].type==type)return (int)i;
	return -1;
}

static int cmd_index(uint32_t type){
	for(size_t i=0;i<ARRAY_SIZE(cmds);i++)if(cmds[i].type==type)return (int)i;
	return -1;
}

uint32_t hfi1_answer(uint32_t cmd){
	int i=cmd_index(cmd);
	return i<0?0:cmds[i].answer;
}

/* Write words as one packet: its size and type first; nothing when it does not fit. */
static int put(void*buf,size_t cap,uint32_t type,const uint32_t*words,size_t n){
	uint32_t*out=buf;
	size_t bytes=(n+2)*sizeof(uint32_t);
	if(!buf)return EINVAL;
	if(bytes>VCODEC_PKT_MAX)return EINVAL;
	if(cap<bytes)return ENOSPC;
	out[0]=(uint32_t)bytes;
	out[1]=type;
	if(n)memcpy(out+2,words,n*sizeof(*words));
	return 0;
}

int venus_hfi_image_version(void*buf,size_t size,uint32_t header_id,uint32_t packet_id){
	(void)header_id;
	(void)packet_id;
	return hfi1_cmd_get_property(buf,size,0,HFI1_PROPERTY_SYS_IMAGE_VERSION);
}

int hfi1_cmd_sys_init(void*buf,size_t cap){
	const uint32_t arch=HFI1_ARCH_OX;
	return put(buf,cap,HFI1_CMD_SYS_INIT,&arch,1);
}

int hfi1_cmd_sys_pc_prep(void*buf,size_t cap){
	return put(buf,cap,HFI1_CMD_SYS_PC_PREP,NULL,0);
}

int hfi1_cmd_property(void*buf,size_t cap,uint32_t session_id,uint32_t prop,const uint32_t*value,unsigned n){
	uint32_t w[24];
	size_t at=0;
	if((n&&!value)||n>ARRAY_SIZE(w)-3)return EINVAL;
	if(session_id)w[at++]=session_id;
	w[at++]=1;
	w[at++]=prop;
	if(n)memcpy(w+at,value,n*sizeof(*value));
	return put(buf,cap,session_id?HFI1_CMD_SESSION_SET_PROPERTY:HFI1_CMD_SYS_SET_PROPERTY,w,at+n);
}

int hfi1_cmd_get_property(void*buf,size_t cap,uint32_t session_id,uint32_t prop){
	const uint32_t sys[]={1,prop},session[]={session_id,1,prop};
	if(!session_id)return put(buf,cap,HFI1_CMD_SYS_GET_PROPERTY,sys,ARRAY_SIZE(sys));
	return put(buf,cap,HFI1_CMD_SESSION_GET_PROPERTY,session,ARRAY_SIZE(session));
}

int hfi1_cmd_session_init(void*buf,size_t cap,uint32_t session_id,uint32_t domain,uint32_t codec){
	const uint32_t w[]={session_id,domain,codec};
	if(!session_id||!codec||(domain!=HFI1_DOMAIN_DECODER&&domain!=HFI1_DOMAIN_ENCODER))return EINVAL;
	return put(buf,cap,HFI1_CMD_SYS_SESSION_INIT,w,ARRAY_SIZE(w));
}

int hfi1_cmd_session(void*buf,size_t cap,uint32_t session_id,uint32_t type){
	switch(type){
		case HFI1_CMD_SYS_SESSION_END:case HFI1_CMD_SESSION_LOAD_RESOURCES:
		case HFI1_CMD_SESSION_START:case HFI1_CMD_SESSION_STOP:
		case HFI1_CMD_SESSION_RELEASE_RESOURCES:case HFI1_CMD_SESSION_CONTINUE:break;
		default:return EINVAL;
	}
	if(!session_id)return EINVAL;
	return put(buf,cap,type,&session_id,1);
}

int hfi1_cmd_flush(void*buf,size_t cap,uint32_t session_id,uint32_t flush_type){
	const uint32_t w[]={session_id,flush_type};
	if(!session_id)return EINVAL;
	return put(buf,cap,HFI1_CMD_SESSION_FLUSH,w,ARRAY_SIZE(w));
}

int hfi1_cmd_empty_buffer(void*buf,size_t cap,uint32_t session_id,bool encoder,const hfi1_frame*f){
	uint32_t hi,lo;
	if(!session_id||!f||!f->addr)return EINVAL;
	hi=(uint32_t)(f->timestamp>>32);
	lo=(uint32_t)f->timestamp;
	if(encoder){
		/* Plane 0: view, time, flags, marks, then sizes before the offset. */
		const uint32_t w[]={session_id,0,hi,lo,f->flags,0,0,f->alloc_len,f->filled_len,f->offset,f->tag,f->addr,0,0};
		return put(buf,cap,HFI1_CMD_SESSION_EMPTY_BUFFER,w,ARRAY_SIZE(w));
	}else{
		const uint32_t w[]={session_id,hi,lo,f->flags,0,0,f->offset,f->alloc_len,f->filled_len,f->tag,f->addr,0,0};
		return put(buf,cap,HFI1_CMD_SESSION_EMPTY_BUFFER,w,ARRAY_SIZE(w));
	}
}

int hfi1_cmd_fill_buffer(void*buf,size_t cap,uint32_t session_id,const hfi1_frame*f){
	uint32_t stream;
	if(!session_id||!f||!f->addr)return EINVAL;
	if(f->buffer_type==HFI1_BUFFER_OUTPUT)stream=0;
	else if(f->buffer_type==HFI1_BUFFER_OUTPUT2)stream=1;
	else return EINVAL;
	const uint32_t w[]={session_id,stream,f->offset,f->alloc_len,f->filled_len,f->tag,f->addr,0,0};
	return put(buf,cap,HFI1_CMD_SESSION_FILL_BUFFER,w,ARRAY_SIZE(w));
}

int hfi1_cmd_buffers(void*buf,size_t cap,uint32_t session_id,bool release,const hfi1_frame*f){
	if(!session_id||!f||!f->addr||!f->buffer_type)return EINVAL;
	/* One buffer per packet; output buffers carry an extradata address after it. */
	if(f->buffer_type==HFI1_BUFFER_OUTPUT||f->buffer_type==HFI1_BUFFER_OUTPUT2){
		const uint32_t w[]={session_id,f->buffer_type,f->alloc_len,0,release?1:f->alloc_len,1,f->addr,0};
		return put(buf,cap,release?HFI1_CMD_SESSION_RELEASE_BUFFERS:HFI1_CMD_SESSION_SET_BUFFERS,w,ARRAY_SIZE(w));
	}else{
		const uint32_t w[]={session_id,f->buffer_type,f->alloc_len,0,release?1:f->alloc_len,1,f->addr};
		return put(buf,cap,release?HFI1_CMD_SESSION_RELEASE_BUFFERS:HFI1_CMD_SESSION_SET_BUFFERS,w,ARRAY_SIZE(w));
	}
}

static int check(const void*pkt,size_t bytes,int index,uint16_t min,bool session){
	const hfi1_pkt_hdr*hdr=pkt;
	if(!pkt)return EINVAL;
	if(bytes<sizeof(*hdr)||hdr->size!=bytes)return EPROTO;
	if(index<0)return 0;
	if(bytes<min||(session&&bytes<sizeof(hfi1_session_hdr)))return EPROTO;
	return 0;
}

int hfi1_check_msg(const void*pkt,size_t bytes){
	int i=pkt&&bytes>=sizeof(hfi1_pkt_hdr)?msg_index(((const hfi1_pkt_hdr*)pkt)->type):-1;
	/* A message the protocol does not have is as malformed as a short one. */
	if(pkt&&bytes>=sizeof(hfi1_pkt_hdr)&&i<0)return EPROTO;
	return check(pkt,bytes,i,i<0?0:msgs[i].min,i<0?false:msgs[i].session);
}

int hfi1_check_cmd(const void*pkt,size_t bytes){
	int i=pkt&&bytes>=sizeof(hfi1_pkt_hdr)?cmd_index(((const hfi1_pkt_hdr*)pkt)->type):-1;
	if(pkt&&bytes>=sizeof(hfi1_pkt_hdr)&&i<0)return EPROTO;
	return check(pkt,bytes,i,i<0?0:cmds[i].min,i<0?false:cmds[i].session);
}

bool hfi1_msg_has_session(uint32_t type){
	int i=msg_index(type);
	return i>=0&&msgs[i].session;
}

uint32_t hfi1_msg_error(const void*pkt,size_t bytes){
	int i;
	uint32_t error;
	if(!pkt||bytes<sizeof(hfi1_pkt_hdr)||(i=msg_index(((const hfi1_pkt_hdr*)pkt)->type))<0||!msgs[i].error)return 0;
	if(bytes<msgs[i].error+sizeof(error))return 0;
	memcpy(&error,(const uint8_t*)pkt+msgs[i].error,sizeof(error));
	return error;
}

/* Words an entry of the sys init property list takes, its id included; 0 when it runs past n. */
static size_t caps_entry(const uint32_t*w,size_t n,hfi1_caps*caps){
	size_t need,count,at;
	switch(w[0]){
		case HFI1_PROPERTY_PARAM_CODEC_SUPPORTED:
			if(n<3)return 0;
			caps->dec_codecs=w[1];
			caps->enc_codecs=w[2];
			return 3;
		case HFI1_PROPERTY_PARAM_MAX_SESSIONS_SUPPORTED:
			if(n<2)return 0;
			caps->max_sessions=w[1];
			return 2;
		case HFI1_PROPERTY_PARAM_CODEC_MASK_SUPPORTED:
			return n<3?0:3;
		case HFI1_PROPERTY_PARAM_CAPABILITY_SUPPORTED:
			/* count, then {type, min, max, step} each */
			if(n<2||w[1]>(n-2)/4)return 0;
			caps->capabilities+=w[1];
			return 2+4*(size_t)w[1];
		case HFI1_PROPERTY_PARAM_PROFILE_LEVEL_SUPPORTED:
			if(n<2||w[1]>(n-2)/2)return 0;
			caps->profile_levels+=w[1];
			return 2+2*(size_t)w[1];
		case HFI1_PROPERTY_PARAM_BUFFER_ALLOC_MODE_SUPPORTED:
			/* buffer type, count, then the modes */
			if(n<3||w[2]>n-3)return 0;
			return 3+(size_t)w[2];
		case HFI1_PROPERTY_PARAM_UNCOMPRESSED_FORMAT_SUPPORTED:
			/* buffer type, count, then {format, planes, 4 words per plane} each */
			if(n<3)return 0;
			count=w[2];
			for(at=3;count--;){
				if(n-at<2||w[at+1]>4)return 0;
				need=2+4*(size_t)w[at+1];
				if(n-at<need)return 0;
				at+=need;
			}
			return at;
		default:
			/* Unknown entries are stepped over a word at a time, as Linux does. */
			return 1;
	}
}

int hfi1_parse_caps(const void*data,size_t bytes,hfi1_caps*caps){
	const uint32_t*w=data;
	size_t n,at=0;
	if(!data||!caps)return EINVAL;
	memset(caps,0,sizeof(*caps));
	if(bytes%4)return EPROTO;
	n=bytes/4;
	while(at<n){
		size_t used=caps_entry(w+at,n-at,caps);
		if(!used)return EPROTO;
		at+=used;
	}
	return 0;
}

/* Transport side (design §6): gen1 commands, and messages taken from the queue. */

/* Send a command; with wait, until the message that answers it for session_id. */
static int call(vcodec_core*core,uint32_t session_id,const void*cmd,bool wait){
	const hfi1_pkt_hdr*hdr=cmd;
	vcodec_hfi_wait w;
	if(!wait)return vcodec_hfi_session_send(core,session_id,cmd,hdr->size);
	/* Gen1 has no packet ids: an answer is matched by session and type. */
	vcodec_hfi_wait_init(&w,session_id,hfi1_answer(hdr->type),VCODEC_PORT_ANY,0);
	return vcodec_hfi_call(core,&w,cmd,hdr->size);
}

static int gen1_sys_init(vcodec_core*core){
	static const uint32_t debug[]={HFI1_DEBUG_MSG_ERROR|HFI1_DEBUG_MSG_FATAL,HFI1_DEBUG_MODE_QUEUE};
	static const uint32_t power_collapse=1;
	uint32_t buf[16];
	int r;
	if((r=hfi1_cmd_sys_init(buf,sizeof(buf)))||(r=call(core,0,buf,true)))return r;
	/* Defaults as Linux sets them; neither is answered. */
	if((r=hfi1_cmd_property(buf,sizeof(buf),0,HFI1_PROPERTY_SYS_DEBUG_CONFIG,debug,ARRAY_SIZE(debug)))||
	   (r=call(core,0,buf,false)))return r;
	if((r=hfi1_cmd_property(buf,sizeof(buf),0,HFI1_PROPERTY_SYS_CODEC_POWER_PLANE_CTRL,&power_collapse,1)))return r;
	return call(core,0,buf,false);
}

static int gen1_sys_image_version(vcodec_core*core){
	uint32_t buf[8];
	int r;
	if((r=venus_hfi_image_version(buf,sizeof(buf),0,0)))return r;
	return call(core,0,buf,true);
}

/* Venus 3xx/4xx do not answer it: WFI and PC_READY say it is ready (Linux venus_suspend_3xx). */
static int gen1_sys_power_collapse(vcodec_core*core){
	uint32_t buf[4];
	int r;
	if((r=hfi1_cmd_sys_pc_prep(buf,sizeof(buf))))return r;
	return call(core,0,buf,false);
}

/* By the message a waiter waits for: the command that asked for it. */
static const char*gen1_cmd_name(uint32_t waited){
	switch(waited){
		case HFI1_MSG_SYS_INIT:return "SYS_INIT";
		case HFI1_MSG_SYS_PC_PREP:return "SYS_PC_PREP";
		case HFI1_MSG_SYS_RELEASE_RESOURCE:return "SYS_RELEASE_RESOURCE";
		case HFI1_MSG_SYS_PROPERTY_INFO:return "SYS_GET_PROPERTY";
		case HFI1_MSG_SYS_SESSION_INIT:return "SYS_SESSION_INIT";
		case HFI1_MSG_SYS_SESSION_END:return "SYS_SESSION_END";
		case HFI1_MSG_SYS_SESSION_ABORT:return "SYS_SESSION_ABORT";
		case HFI1_MSG_SYS_PING_ACK:return "SYS_PING";
		case HFI1_MSG_SESSION_LOAD_RESOURCES:return "SESSION_LOAD_RESOURCES";
		case HFI1_MSG_SESSION_START:return "SESSION_START";
		case HFI1_MSG_SESSION_STOP:return "SESSION_STOP";
		case HFI1_MSG_SESSION_EMPTY_BUFFER:return "SESSION_EMPTY_BUFFER";
		case HFI1_MSG_SESSION_FILL_BUFFER:return "SESSION_FILL_BUFFER";
		case HFI1_MSG_SESSION_FLUSH:return "SESSION_FLUSH";
		case HFI1_MSG_SESSION_PROPERTY_INFO:return "SESSION_GET_PROPERTY";
		case HFI1_MSG_SESSION_RELEASE_BUFFERS:return "SESSION_RELEASE_BUFFERS";
		case HFI1_MSG_SESSION_RELEASE_RESOURCES:return "SESSION_RELEASE_RESOURCES";
		default:return NULL;
	}
}

/* Errors a session can carry on with (Linux venus event_session_error). */
static bool benign(uint32_t error){
	switch(error){
		case HFI1_ERR_SESSION_INVALID_SCALE_FACTOR:case HFI1_ERR_SESSION_UNSUPPORT_BUFFERTYPE:
		case HFI1_ERR_SESSION_UNSUPPORTED_SETTING:case HFI1_ERR_SESSION_UPSCALE_NOT_SUPPORTED:return true;
		default:return false;
	}
}

/*
 * The capabilities SYS_INIT reports (design §10). A list that cannot be
 * read is a firmware this driver does not understand: EPROTO, which the
 * transport turns into a system error, never a boot on guessed tables.
 */
static int sys_init_done(vcodec_core*core,const uint32_t*msg,size_t size){
	hfi1_caps caps;
	int r;
	/* hdr, error, num_properties, then the properties */
	core->fw_caps.valid=false;
	if(size<16)return EPROTO;
	if((r=hfi1_parse_caps(msg+4,size-16,&caps)))return r==EINVAL?EPROTO:r;
	core->fw_caps=(vcodec_fw_caps){
		.valid=true,.dec_codecs=caps.dec_codecs,.enc_codecs=caps.enc_codecs,.max_sessions=caps.max_sessions,
	};
	return 0;
}

static int gen1_parse_msg(vcodec_core*core,const void*msg,size_t size){
	const hfi1_pkt_hdr*hdr=msg;
	vcodec_hfi_resp resp={.port=VCODEC_PORT_ANY,.pkt=msg,.size=size};
	int r;
	if((r=hfi1_check_msg(msg,size)))return r;
	resp.type=hdr->type;
	if(hfi1_msg_has_session(hdr->type))resp.session_id=((const hfi1_session_hdr*)msg)->session_id;
	switch(hdr->type){
		case HFI1_MSG_EVENT_NOTIFY:{
			const hfi1_event*ev=msg;
			if(ev->event_id==HFI1_EVENT_SYS_ERROR)return EIO;
			if(ev->event_id==HFI1_EVENT_SESSION_ERROR&&!benign(ev->data1))
				vcodec_hfi_fail_session(core,resp.session_id,EIO);
			break;
		}
		case HFI1_MSG_SYS_INIT:
			resp.result=hfi1_msg_error(msg,size)?EIO:0;
			if(!resp.result&&(r=sys_init_done(core,msg,size)))return r;
			vcodec_hfi_complete(core,&resp);
			break;
		case HFI1_MSG_SYS_PROPERTY_INFO:{
			/* hdr, num_properties, property, then its data */
			const uint32_t*w=msg;
			resp.result=w[2]&&w[3]==HFI1_PROPERTY_SYS_IMAGE_VERSION&&size>16?0:EIO;
			if(!resp.result)vcodec_hfi_store_version(core,w+4,size-16);
			vcodec_hfi_complete(core,&resp);
			break;
		}
		case HFI1_MSG_SYS_DEBUG:case HFI1_MSG_SYS_COV:case HFI1_MSG_SYS_IDLE:
			break;
		default:
			resp.result=hfi1_msg_error(msg,size)?EIO:0;
			vcodec_hfi_complete(core,&resp);
			break;
	}
	if(resp.session_id)vcodec_hfi_session_msg(core,resp.session_id,msg,size);
	return 0;
}

/* A debug packet's text, terminated in place; coverage packets have none. */
static const char*gen1_debug_text(void*pkt,size_t size){
	hfi1_debug_hdr*hdr=pkt;
	char*text=(char*)pkt+sizeof(*hdr);
	if(size<=sizeof(*hdr)||hdr->hdr.size!=size||hdr->hdr.type!=HFI1_MSG_SYS_DEBUG)return NULL;
	((char*)pkt)[size]=0;
	return vcodec_hfi_clean_text(text);
}

/* Session side: one HFI 4xx session per instance; ports become buffer types. */

static uint32_t gen1_codec(const vcodec_inst*inst){
	static const struct{const char*name;uint32_t codec;bool enc;}map[]={
		{"h264",HFI1_CODEC_H264,true},
		{"hevc",HFI1_CODEC_HEVC,true},
		{"vp9",HFI1_CODEC_VP9,false},
		{"vp8",HFI1_CODEC_VP8,true},
		{"mpeg2",HFI1_CODEC_MPEG2,false},
	};
	if(!inst->codec)return 0;
	for(size_t i=0;i<ARRAY_SIZE(map);i++)if(!strcmp(map[i].name,inst->codec))
		return inst->direction!=VCODEC_ENCODE||map[i].enc?map[i].codec:0;
	return 0;
}

static bool encoder(const vcodec_inst*inst){
	return inst->direction==VCODEC_ENCODE;
}

/* The buffer type a port's property applies to: the input is HFI1_BUFFER_INPUT. */
static uint32_t port_buffer(const vcodec_inst*inst,unsigned port){
	if(port==VCODEC_PORT_BITSTREAM)return encoder(inst)?HFI1_BUFFER_OUTPUT:HFI1_BUFFER_INPUT;
	if(port==VCODEC_PORT_RAW)return encoder(inst)?HFI1_BUFFER_INPUT:HFI1_BUFFER_OUTPUT;
	if(port==VCODEC_PORT_RAW_SECONDARY)return encoder(inst)?0:HFI1_BUFFER_OUTPUT2;
	return 0;
}

static bool session_ok(const vcodec_inst*inst){
	return inst&&inst->core&&inst->session_id;
}

static int session_cmd(vcodec_inst*inst,uint32_t type){
	uint32_t buf[4];
	int r;
	if(!session_ok(inst))return EINVAL;
	if((r=hfi1_cmd_session(buf,sizeof(buf),inst->session_id,type)))return r;
	return call(inst->core,inst->session_id,buf,hfi1_answer(type)!=0);
}

static int set_prop(vcodec_inst*inst,uint32_t prop,const uint32_t*value,unsigned n){
	uint32_t buf[32];
	int r;
	if((r=hfi1_cmd_property(buf,sizeof(buf),inst->session_id,prop,value,n)))return r;
	return call(inst->core,inst->session_id,buf,false);
}

static int gen1_session_open(vcodec_inst*inst){
	uint32_t buf[8],codec;
	int r;
	if(!session_ok(inst)||!(codec=gen1_codec(inst)))return EINVAL;
	if((r=hfi1_cmd_session_init(buf,sizeof(buf),inst->session_id,
		encoder(inst)?HFI1_DOMAIN_ENCODER:HFI1_DOMAIN_DECODER,codec)))return r;
	return call(inst->core,inst->session_id,buf,true);
}

static int gen1_session_close(vcodec_inst*inst){
	return session_cmd(inst,HFI1_CMD_SYS_SESSION_END);
}

/* HFI 4xx starts the session as a whole: D calls it once both ports are set up. */
static int gen1_session_start(vcodec_inst*inst,unsigned port){
	int r;
	(void)port;
	if((r=session_cmd(inst,HFI1_CMD_SESSION_LOAD_RESOURCES)))return r;
	return session_cmd(inst,HFI1_CMD_SESSION_START);
}

static int gen1_session_stop(vcodec_inst*inst,unsigned port){
	int r;
	(void)port;
	if((r=session_cmd(inst,HFI1_CMD_SESSION_STOP)))return r;
	return session_cmd(inst,HFI1_CMD_SESSION_RELEASE_RESOURCES);
}

/* After a sequence change the firmware waits to be told to go on. */
static int gen1_session_resume(vcodec_inst*inst,unsigned port){
	(void)port;
	return session_cmd(inst,HFI1_CMD_SESSION_CONTINUE);
}

/* An empty input buffer with EOS; Linux points it at a dummy address. */
#define GEN1_DRAIN_ADDR 0xdeadb000U

static int gen1_session_drain(vcodec_inst*inst){
	uint32_t buf[16];
	const hfi1_frame f={.buffer_type=HFI1_BUFFER_INPUT,.addr=GEN1_DRAIN_ADDR,.flags=HFI1_BUFFERFLAG_EOS,.tag=UINT32_MAX};
	int r;
	if(!session_ok(inst))return EINVAL;
	if((r=hfi1_cmd_empty_buffer(buf,sizeof(buf),inst->session_id,encoder(inst),&f)))return r;
	return call(inst->core,inst->session_id,buf,false);
}

static const uint32_t gen1_internal[]={
	[VCODEC_BUF_PERSIST]=HFI1_BUFFER_INTERNAL_PERSIST,
	[VCODEC_BUF_PERSIST_1]=HFI1_BUFFER_INTERNAL_PERSIST_1,
	[VCODEC_BUF_SCRATCH]=HFI1_BUFFER_INTERNAL_SCRATCH,
	[VCODEC_BUF_SCRATCH_1]=HFI1_BUFFER_INTERNAL_SCRATCH_1,
	[VCODEC_BUF_SCRATCH_2]=HFI1_BUFFER_INTERNAL_SCRATCH_2,
};

static int gen1_session_queue(vcodec_inst*inst,const vcodec_hfi_buf*b){
	uint32_t buf[16];
	hfi1_frame f;
	bool release;
	int r;
	if(!session_ok(inst)||!b||!b->iova||b->iova>UINT32_MAX)return EINVAL;
	release=b->flags&VCODEC_BUF_F_RELEASE;
	f=(hfi1_frame){
		.addr=(uint32_t)b->iova,.alloc_len=b->size,.filled_len=b->data_size,.offset=b->data_offset,
		.tag=b->index,.timestamp=b->timestamp/1000,
	};
	if(b->flags&VCODEC_BUF_F_EOS)f.flags|=HFI1_BUFFERFLAG_EOS;
	if(b->flags&VCODEC_BUF_F_CODEC_CONFIG)f.flags|=HFI1_BUFFERFLAG_CODECCONFIG;
	if(b->flags&VCODEC_BUF_F_READONLY)f.flags|=HFI1_BUFFERFLAG_READONLY;
	if((unsigned)b->type<ARRAY_SIZE(gen1_internal)&&gen1_internal[b->type]){
		/* Internal buffers are registered, and a release is answered. */
		f.buffer_type=gen1_internal[b->type];
		if((r=hfi1_cmd_buffers(buf,sizeof(buf),inst->session_id,release,&f)))return r;
		return call(inst->core,inst->session_id,buf,release);
	}
	if(release)return EINVAL;
	if((b->type==VCODEC_BUF_BITSTREAM&&!encoder(inst))||(b->type==VCODEC_BUF_RAW&&encoder(inst))){
		f.buffer_type=HFI1_BUFFER_INPUT;
		r=hfi1_cmd_empty_buffer(buf,sizeof(buf),inst->session_id,encoder(inst),&f);
	}else if(b->type==VCODEC_BUF_RAW||b->type==VCODEC_BUF_BITSTREAM||b->type==VCODEC_BUF_RAW_SECONDARY||
		 b->type==VCODEC_BUF_DPB){
		/* Split mode: the driver's DPB is filled on OUTPUT like a frame. */
		f.buffer_type=b->type==VCODEC_BUF_RAW_SECONDARY?HFI1_BUFFER_OUTPUT2:HFI1_BUFFER_OUTPUT;
		r=hfi1_cmd_fill_buffer(buf,sizeof(buf),inst->session_id,&f);
	}else return EINVAL;
	/* Buffers come back in messages to the session. */
	return r?r:call(inst->core,inst->session_id,buf,false);
}

static int gen1_session_set_prop(vcodec_inst*inst,unsigned port,vcodec_prop prop,const uint32_t*value,unsigned n){
	uint32_t v[16],type;
	if(!session_ok(inst)||(n&&!value))return EINVAL;
	type=port_buffer(inst,port);
	switch(prop){
		case VCODEC_PROP_COLOR_FORMAT:
			if(n!=1||!type)return EINVAL;
			v[0]=type;
			if(value[0]==VCODEC_COLOR_NV12)v[1]=HFI1_COLOR_FORMAT_NV12;
			else if(value[0]==VCODEC_COLOR_P010)v[1]=HFI1_COLOR_FORMAT_P010;
			else if(value[0]==VCODEC_COLOR_NV12_UBWC)v[1]=HFI1_COLOR_FORMAT_NV12_UBWC;
			else if(value[0]==VCODEC_COLOR_TP10_UBWC)v[1]=HFI1_COLOR_FORMAT_YUV420_TP10_UBWC;
			else return EINVAL;
			return set_prop(inst,HFI1_PROPERTY_PARAM_UNCOMPRESSED_FORMAT_SELECT,v,2);
		case VCODEC_PROP_RESOLUTION:case VCODEC_PROP_RAW_RESOLUTION:
			if(n!=1||!type)return EINVAL;
			v[0]=type;
			v[1]=value[0]>>16;
			v[2]=value[0]&0xffff;
			return set_prop(inst,HFI1_PROPERTY_PARAM_FRAME_SIZE,v,3);
		case VCODEC_PROP_PROFILE_LEVEL:
			if(n!=2)return EINVAL;
			return set_prop(inst,HFI1_PROPERTY_PARAM_PROFILE_LEVEL_CURRENT,value,2);
		case VCODEC_PROP_STAGE:
			if(n!=1)return EINVAL;
			return set_prop(inst,HFI1_PROPERTY_PARAM_WORK_MODE,value,1);
		case VCODEC_PROP_PIPE:
			if(n!=1)return EINVAL;
			return set_prop(inst,HFI1_PROPERTY_PARAM_WORK_ROUTE,value,1);
		case VCODEC_PROP_FRAME_RATE:
			if(n!=1||!type)return EINVAL;
			v[0]=type;
			v[1]=value[0];
			return set_prop(inst,HFI1_PROPERTY_CONFIG_FRAME_RATE,v,2);
		case VCODEC_PROP_DECODE_ORDER:
			if(n!=1)return EINVAL;
			v[0]=value[0]?HFI1_OUTPUT_ORDER_DECODE:HFI1_OUTPUT_ORDER_DISPLAY;
			return set_prop(inst,HFI1_PROPERTY_PARAM_VDEC_OUTPUT_ORDER,v,1);
		case VCODEC_PROP_BUFFER_COUNT:
			if(n!=1||!type)return EINVAL;
			/* HFI 4xx: type, actual count, the host's minimum */
			v[0]=type;
			v[1]=v[2]=value[0];
			return set_prop(inst,HFI1_PROPERTY_PARAM_BUFFER_COUNT_ACTUAL,v,3);
		case VCODEC_PROP_BUFFER_SIZE:
			if(n!=1||!type)return EINVAL;
			v[0]=type;
			v[1]=value[0];
			return set_prop(inst,HFI1_PROPERTY_PARAM_BUFFER_SIZE_ACTUAL,v,2);
		case VCODEC_PROP_STREAM_ENABLE:
			if(n!=2||value[0]>1)return EINVAL;
			v[0]=value[0]?HFI1_BUFFER_OUTPUT2:HFI1_BUFFER_OUTPUT;
			v[1]=value[1]!=0;
			v[2]=v[3]=0;
			return set_prop(inst,HFI1_PROPERTY_PARAM_VDEC_MULTI_STREAM,v,4);
		case VCODEC_PROP_CONTINUE_DATA:
			if(n!=1)return EINVAL;
			v[0]=value[0]!=0;
			return set_prop(inst,HFI1_PROPERTY_PARAM_VDEC_CONTINUE_DATA_TRANSFER,v,1);
		case VCODEC_PROP_CONCEAL_COLOR:
			if(n!=1)return EINVAL;
			/* 8-bit and 10-bit colours (HFI 4xx), packed as Linux packs them. */
			v[0]=(value[0]&0xff)|((value[0]>>10&0xff)<<8)|((value[0]>>20&0xff)<<16);
			v[1]=value[0];
			return set_prop(inst,HFI1_PROPERTY_PARAM_VDEC_CONCEAL_COLOR,v,2);
		case VCODEC_PROP_BITRATE:
			if(n!=1)return EINVAL;
			v[0]=value[0];
			v[1]=0;
			return set_prop(inst,HFI1_PROPERTY_CONFIG_VENC_TARGET_BITRATE,v,2);
		case VCODEC_PROP_RATE_CONTROL:{
			static const uint32_t rc[]={
				[VCODEC_RC_VBR]=HFI1_RATE_CONTROL_VBR_CFR,[VCODEC_RC_CBR]=HFI1_RATE_CONTROL_CBR_CFR,
				[VCODEC_RC_CQ]=HFI1_RATE_CONTROL_CQ,[VCODEC_RC_OFF]=HFI1_RATE_CONTROL_OFF,
			};
			if(n!=1||value[0]>=ARRAY_SIZE(rc))return EINVAL;
			return set_prop(inst,HFI1_PROPERTY_PARAM_VENC_RATE_CONTROL,&rc[value[0]],1);
		}
		case VCODEC_PROP_GOP:
			if(n!=1||!value[0])return EINVAL;
			v[0]=value[0]-1;
			v[1]=0;
			return set_prop(inst,HFI1_PROPERTY_CONFIG_VENC_INTRA_PERIOD,v,2);
		case VCODEC_PROP_REQUEST_KEYFRAME:
			return set_prop(inst,HFI1_PROPERTY_CONFIG_VENC_REQUEST_SYNC_FRAME,NULL,0);
		case VCODEC_PROP_HEADER_MODE:
			/* Parameter sets with every sync frame, or apart (venus V4L2_CID_MPEG_VIDEO_HEADER_MODE). */
			if(n!=1)return EINVAL;
			v[0]=value[0]==VCODEC_HEADER_WITH_KEYFRAME;
			return set_prop(inst,HFI1_PROPERTY_CONFIG_VENC_SYNC_FRAME_SEQUENCE_HEADER,v,1);
		case VCODEC_PROP_CORE_USAGE:
			if(n!=1||(value[0]!=VCODEC_CORE_1&&value[0]!=VCODEC_CORE_2))return EINVAL;
			return set_prop(inst,HFI1_PROPERTY_CONFIG_VIDEOCORES_USAGE,value,1);
		case VCODEC_PROP_IDR_PERIOD:
			if(n!=1)return EINVAL;
			return set_prop(inst,HFI1_PROPERTY_CONFIG_VENC_IDR_PERIOD,value,1);
		case VCODEC_PROP_VUI_TIMING:
			/* enable, fixed frame rate, time scale in ns (venus venc_set_properties) */
			if(n!=1)return EINVAL;
			v[0]=v[1]=value[0]!=0;
			v[2]=1000000000U;
			return set_prop(inst,HFI1_PROPERTY_PARAM_VENC_H264_VUI_TIMING_INFO,v,3);
		case VCODEC_PROP_QP_RANGE:
			/*
			 * QP_RANGE_V2 (HFI 4xx; SESSION_QP_RANGE is not): {qp_packed,
			 * layer_id, enable, reserved[3]} for min then max, and 4 words
			 * reserved; one QP for I, P and B, all layers (venus hfi_cmds.c).
			 */
			if(n!=2||value[0]>value[1]||value[1]>0xffU)return EINVAL;
			memset(v,0,sizeof(v));
			for(unsigned i=0;i<2;i++){
				v[i*6]=value[i]|value[i]<<8|value[i]<<16;
				v[i*6+1]=0xffU;
				v[i*6+2]=7U;
			}
			return set_prop(inst,HFI1_PROPERTY_PARAM_VENC_SESSION_QP_RANGE_V2,v,16);
		case VCODEC_PROP_FRAME_QP:
			/* HFI 4xx takes no SESSION_QP: the initial QPs, I, P and B enabled. */
			if(n!=3||value[0]>0xffU||value[1]>0xffU||value[2]>0xffU)return EINVAL;
			memcpy(v,value,3*sizeof(*v));
			v[3]=7U;
			return set_prop(inst,HFI1_PROPERTY_PARAM_VENC_INITIAL_QP,v,4);
		case VCODEC_PROP_LTR_COUNT:
			/* mode, count, trust mode (venus venc_set_properties, iris_set_ltr_count_gen1) */
			if(n!=1||value[0]>VCODEC_LTR_MAX_GEN1)return EINVAL;
			v[0]=HFI1_LTR_MODE_MANUAL;
			v[1]=value[0];
			v[2]=1;
			return set_prop(inst,HFI1_PROPERTY_PARAM_VENC_LTRMODE,v,3);
		case VCODEC_PROP_LTR_MARK:
			if(n!=1||value[0]>=VCODEC_LTR_MAX_GEN1)return EINVAL;
			return set_prop(inst,HFI1_PROPERTY_CONFIG_VENC_MARKLTRFRAME,value,1);
		case VCODEC_PROP_LTR_USE:
			/* the references, constrained, no frame count (venus venc_op_s_ctrl) */
			if(n!=1||!value[0]||value[0]>=1U<<VCODEC_LTR_MAX_GEN1)return EINVAL;
			v[0]=value[0];
			v[1]=1;
			v[2]=0;
			return set_prop(inst,HFI1_PROPERTY_CONFIG_VENC_USELTRFRAME,v,3);
		default:
			return ENOTSUP;
	}
}

/* HFI 4xx has no subscriptions: settings changes are switched on by a property. */
static int gen1_session_subscribe(vcodec_inst*inst,unsigned port,bool settings_change,const vcodec_prop*props,unsigned n){
	static const uint32_t on=1;
	(void)port;
	(void)props;
	(void)n;
	if(!session_ok(inst))return EINVAL;
	if(!settings_change)return 0;
	return set_prop(inst,HFI1_PROPERTY_PARAM_VDEC_ENABLE_SUFFICIENT_SEQCHANGE_EVENT,&on,1);
}

static int gen1_session_flush(vcodec_inst*inst){
	uint32_t buf[4];
	int r;
	if(!session_ok(inst))return EINVAL;
	if((r=hfi1_cmd_flush(buf,sizeof(buf),inst->session_id,HFI1_FLUSH_ALL)))return r;
	/* Answered once every buffer is back. */
	return call(inst->core,inst->session_id,buf,true);
}

static vcodec_buf_kind gen1_kind(const vcodec_inst*inst,uint32_t type){
	switch(type){
		/* An encoder takes frames in and gives bitstreams out. */
		case HFI1_BUFFER_INPUT:return encoder(inst)?VCODEC_BUF_RAW:VCODEC_BUF_BITSTREAM;
		/* A decoder in split mode: OUTPUT carries the DPB, OUTPUT2 the frames. */
		case HFI1_BUFFER_OUTPUT:return encoder(inst)?VCODEC_BUF_BITSTREAM:VCODEC_BUF_DPB;
		case HFI1_BUFFER_OUTPUT2:return VCODEC_BUF_RAW_SECONDARY;
		case HFI1_BUFFER_INTERNAL_PERSIST:return VCODEC_BUF_PERSIST;
		case HFI1_BUFFER_INTERNAL_PERSIST_1:return VCODEC_BUF_PERSIST_1;
		case HFI1_BUFFER_INTERNAL_SCRATCH:return VCODEC_BUF_SCRATCH;
		case HFI1_BUFFER_INTERNAL_SCRATCH_1:return VCODEC_BUF_SCRATCH_1;
		case HFI1_BUFFER_INTERNAL_SCRATCH_2:return VCODEC_BUF_SCRATCH_2;
		default:return (vcodec_buf_kind)-1;
	}
}

/*
 * BUFFER_REQUIREMENTS: {type, size, region, count_min, count_min_host, count_actual, contiguous, alignment} each:
 * HFI 4xx moved count_min into the older hold count's word (Linux hfi_bufreq_get_count_min).
 */
static int gen1_session_requirements(vcodec_inst*inst,vcodec_buf_req*req,unsigned max,unsigned*count){
	uint32_t cmd[8],reply[128];
	vcodec_hfi_wait w;
	size_t words;
	unsigned n=0;
	int r;
	if(!session_ok(inst)||!req||!count)return EINVAL;
	if((r=hfi1_cmd_get_property(cmd,sizeof(cmd),inst->session_id,HFI1_PROPERTY_CONFIG_BUFFER_REQUIREMENTS)))return r;
	vcodec_hfi_wait_init(&w,inst->session_id,HFI1_MSG_SESSION_PROPERTY_INFO,VCODEC_PORT_ANY,0);
	w.reply=reply;
	w.cap=sizeof(reply);
	if((r=vcodec_hfi_call(inst->core,&w,cmd,cmd[0])))return r;
	/* shdr, num_properties, property, then the entries */
	if(w.len<20||reply[4]!=HFI1_PROPERTY_CONFIG_BUFFER_REQUIREMENTS)return EPROTO;
	words=MIN(w.len,(size_t)reply[0])/4U;
	uint32_t limit=vcodec_fw_buffer_limit(inst->core->soc);
	for(size_t at=5;at+8<=words&&n<max;at+=8){
		vcodec_buf_kind kind=gen1_kind(inst,reply[at]);
		if((int)kind<0)continue;
		/* The host allocates what is asked here. */
		if(reply[at+1]>limit||reply[at+3]>VCODEC_MAX_IBUFS||reply[at+5]>VCODEC_MAX_IBUFS)return EPROTO;
		req[n++]=(vcodec_buf_req){
			.kind=kind,.size=reply[at+1],.count_min=reply[at+3],.count_actual=reply[at+5],
		};
	}
	*count=n;
	return 0;
}

/* The properties of a SEQUENCE_CHANGED event, each id then its words (venus event_seq_changed). */
static void seq_changed(const uint32_t*w,size_t words,uint32_t props,vcodec_event*ev){
	size_t at=6;
	while(props--&&at<words){
		uint32_t id=w[at++];
		size_t need;
		switch(id){
			case HFI1_PROPERTY_PARAM_FRAME_SIZE:need=3;break;
			case HFI1_PROPERTY_PARAM_PROFILE_LEVEL_CURRENT:need=2;break;
			case HFI1_PROPERTY_PARAM_VDEC_PIXEL_BITDEPTH:need=2;break;
			case HFI1_PROPERTY_PARAM_VDEC_PIC_STRUCT:case HFI1_PROPERTY_PARAM_VDEC_COLOUR_SPACE:
			case HFI1_PROPERTY_CONFIG_VDEC_ENTROPY:need=1;break;
			case HFI1_PROPERTY_CONFIG_BUFFER_REQUIREMENTS:need=8;break;
			case HFI1_INDEX_EXTRADATA_INPUT_CROP:need=7;break;
			case HFI1_PROPERTY_PARAM_VDEC_DPB_COUNTS:need=5;break;
			default:need=0;break;
		}
		if(words-at<need)return;
		if(id==HFI1_PROPERTY_PARAM_FRAME_SIZE){
			ev->width=w[at+1];
			ev->height=w[at+2];
		}else if(id==HFI1_PROPERTY_PARAM_VDEC_PIXEL_BITDEPTH){
			ev->bit_depth=w[at+1]==HFI1_BITDEPTH_10?10:8;
		}else if(id==HFI1_PROPERTY_CONFIG_BUFFER_REQUIREMENTS){
			if(w[at+3]>ev->min_buffers)ev->min_buffers=w[at+3];
		}else if(id==HFI1_PROPERTY_PARAM_VDEC_DPB_COUNTS){
			if(w[at+4]>ev->min_buffers)ev->min_buffers=w[at+4];
		}
		at+=need;
	}
}

static void gen1_session_events(vcodec_inst*inst,const void*msg,size_t size,
	void(*emit)(vcodec_inst*inst,const vcodec_event*ev)){
	const uint32_t*w=msg;
	size_t words=size/4U;
	vcodec_event ev={0};
	switch(w[1]){
		case HFI1_MSG_SESSION_EMPTY_BUFFER:
			/* shdr, error, offset, filled, input tag, packet buffer: a bitstream, or an encoder's frame */
			ev=(vcodec_event){.kind=VCODEC_EV_BUFFER,.buf=encoder(inst)?VCODEC_BUF_RAW:VCODEC_BUF_BITSTREAM,.index=w[6],
				.iova=w[7],.data_size=w[5]};
			if(w[3])ev.flags|=VCODEC_EVF_CORRUPT;
			emit(inst,&ev);
			break;
		case HFI1_MSG_SESSION_FILL_BUFFER:{
			uint32_t flags,picture;
			if(encoder(inst)){
				/* The compressed answer: shdr, timestamp, error, flags, ... filled, tags, picture, address. */
				if(words<18){
					vcodec_hfi_session_fault(inst->core,EPROTO);
					break;
				}
				ev=(vcodec_event){
					.kind=VCODEC_EV_BUFFER,.buf=VCODEC_BUF_BITSTREAM,.index=w[14],.iova=w[16],
					.data_offset=w[10],.data_size=w[12],.timestamp=((uint64_t)w[3]<<32|w[4])*1000U,
				};
				if(w[6]&HFI1_BUFFERFLAG_EOS)ev.flags|=VCODEC_EVF_EOS;
				if(w[5])ev.flags|=VCODEC_EVF_CORRUPT;
				if(w[15]&(HFI1_PICTURE_I|HFI1_PICTURE_IDR))ev.flags|=VCODEC_EVF_KEY;
				emit(inst,&ev);
				break;
			}
			/* Review M5: a decoder's answer short of its form is a firmware fault, not nothing. */
			if(words<25){
				vcodec_hfi_session_fault(inst->core,EPROTO);
				break;
			}
			flags=w[8];
			picture=w[22];
			ev=(vcodec_event){
				.kind=VCODEC_EV_BUFFER,.buf=w[3]?VCODEC_BUF_RAW_SECONDARY:VCODEC_BUF_DPB,.index=w[21],.iova=w[23],
				.data_offset=w[14],.data_size=w[13],.timestamp=((uint64_t)w[6]<<32|w[7])*1000U,
			};
			if(flags&HFI1_BUFFERFLAG_EOS)ev.flags|=VCODEC_EVF_EOS;
			if(flags&HFI1_BUFFERFLAG_DATACORRUPT||w[5])ev.flags|=VCODEC_EVF_CORRUPT;
			if(picture&(HFI1_PICTURE_I|HFI1_PICTURE_IDR))ev.flags|=VCODEC_EVF_KEY;
			emit(inst,&ev);
			break;
		}
		case HFI1_MSG_EVENT_NOTIFY:
			if(w[3]==HFI1_EVENT_SEQUENCE_CHANGED){
				ev=(vcodec_event){.kind=VCODEC_EV_SETTINGS,.sufficient=w[4]==HFI1_EVENT_DATA_SEQUENCE_CHANGED_SUFFICIENT};
				seq_changed(w,words,w[5],&ev);
				if(ev.width&&ev.height)emit(inst,&ev);
			}else if(w[3]==HFI1_EVENT_SESSION_ERROR&&!benign(w[4])){
				emit(inst,&(vcodec_event){.kind=VCODEC_EV_ERROR,.error=EIO});
			}else if(w[3]==HFI1_EVENT_RELEASE_BUFFER_REFERENCE&&words>=9){
				emit(inst,&(vcodec_event){.kind=VCODEC_EV_RELEASE,.iova=w[6],.index=w[8]});
			}
			break;
		default:
			break;
	}
}

const vcodec_hfi_ops vcodec_hfi_gen1_ops={
	.sys_init=gen1_sys_init,
	.sys_image_version=gen1_sys_image_version,
	.sys_power_collapse=gen1_sys_power_collapse,
	.cmd_name=gen1_cmd_name,
	.session_open=gen1_session_open,
	.session_close=gen1_session_close,
	.session_start=gen1_session_start,
	.session_stop=gen1_session_stop,
	.session_drain=gen1_session_drain,
	.session_resume=gen1_session_resume,
	.session_queue=gen1_session_queue,
	.session_set_prop=gen1_session_set_prop,
	.session_subscribe=gen1_session_subscribe,
	.session_flush=gen1_session_flush,
	.session_requirements=gen1_session_requirements,
	.session_events=gen1_session_events,
	.parse_msg=gen1_parse_msg,
	.debug_text=gen1_debug_text,
};
