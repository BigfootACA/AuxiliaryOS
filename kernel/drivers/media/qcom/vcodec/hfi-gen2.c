// SPDX-License-Identifier: GPL-2.0-only
#include<defines.h>
#include<errno.h>
#include<string.h>
#include"vcodec-internal.h"
#include"hfi-gen2.h"

#define F_INTR HFI2_HOST_INTR_REQUIRED
#define F_RESP HFI2_HOST_RESPONSE_REQUIRED
#define F_KEEP HFI2_HOST_NON_DISCARDABLE

/* The payload type each known property is set with, as the firmware takes it. */
static const struct{uint32_t prop,payload;}props[]={
	{HFI2_PROP_IMAGE_VERSION,HFI2_PAYLOAD_STRING},
	{HFI2_PROP_INTRA_FRAME_POWER_COLLAPSE,HFI2_PAYLOAD_U32},
	{HFI2_PROP_CODEC,HFI2_PAYLOAD_U32_ENUM},
	{HFI2_PROP_COLOR_FORMAT,HFI2_PAYLOAD_U32_ENUM},
	{HFI2_PROP_BITSTREAM_RESOLUTION,HFI2_PAYLOAD_U32},
	{HFI2_PROP_LINEAR_STRIDE_SCANLINE,HFI2_PAYLOAD_64_PACKED},
	{HFI2_PROP_CROP_OFFSETS,HFI2_PAYLOAD_64_PACKED},
	{HFI2_PROP_PROFILE,HFI2_PAYLOAD_U32_ENUM},
	{HFI2_PROP_LEVEL,HFI2_PAYLOAD_U32_ENUM},
	{HFI2_PROP_TIER,HFI2_PAYLOAD_U32_ENUM},
	{HFI2_PROP_STAGE,HFI2_PAYLOAD_U32},
	{HFI2_PROP_PIPE,HFI2_PAYLOAD_U32},
	{HFI2_PROP_FRAME_RATE,HFI2_PAYLOAD_Q16},
	{HFI2_PROP_LUMA_CHROMA_BIT_DEPTH,HFI2_PAYLOAD_U32},
	{HFI2_PROP_CODED_FRAMES,HFI2_PAYLOAD_U32},
	{HFI2_PROP_BUFFER_HOST_MAX_COUNT,HFI2_PAYLOAD_U32},
	{HFI2_PROP_BUFFER_FW_MIN_OUTPUT_COUNT,HFI2_PAYLOAD_U32},
	{HFI2_PROP_PIC_ORDER_CNT_TYPE,HFI2_PAYLOAD_U32},
	{HFI2_PROP_RATE_CONTROL,HFI2_PAYLOAD_U32_ENUM},
	{HFI2_PROP_QP_PACKED,HFI2_PAYLOAD_32_PACKED},
	{HFI2_PROP_MIN_QP_PACKED,HFI2_PAYLOAD_32_PACKED},
	{HFI2_PROP_MAX_QP_PACKED,HFI2_PAYLOAD_32_PACKED},
	{HFI2_PROP_LTR_COUNT,HFI2_PAYLOAD_U32},
	{HFI2_PROP_LTR_MARK,HFI2_PAYLOAD_U32},
	{HFI2_PROP_LTR_USE,HFI2_PAYLOAD_U32},
	{HFI2_PROP_TOTAL_BITRATE,HFI2_PAYLOAD_U32},
	{HFI2_PROP_MAX_GOP_FRAMES,HFI2_PAYLOAD_U32},
	{HFI2_PROP_SIGNAL_COLOR_INFO,HFI2_PAYLOAD_32_PACKED},
	{HFI2_PROP_DECODE_ORDER_OUTPUT,HFI2_PAYLOAD_U32},
	{HFI2_PROP_PICTURE_TYPE,HFI2_PAYLOAD_U32},
	{HFI2_PROP_DEC_DEFAULT_HEADER,HFI2_PAYLOAD_U32},
	{HFI2_PROP_NO_OUTPUT,HFI2_PAYLOAD_U32},
	{HFI2_PROP_WORST_COMPRESSION_RATIO,HFI2_PAYLOAD_U32},
	{HFI2_PROP_WORST_COMPLEXITY_FACTOR,HFI2_PAYLOAD_U32},
	{HFI2_PROP_RAW_RESOLUTION,HFI2_PAYLOAD_32_PACKED},
	{HFI2_PROP_REQUEST_SYNC_FRAME,HFI2_PAYLOAD_U32_ENUM},
	{HFI2_PROP_SEQ_HEADER_MODE,HFI2_PAYLOAD_U32_ENUM},
	{HFI2_PROP_OPB_ENABLE,HFI2_PAYLOAD_U32},
	{HFI2_PROP_COMV_BUFFER_COUNT,HFI2_PAYLOAD_U32},
};

/* Session commands: host flags and payload type. */
static const struct{uint32_t type,flags,payload;}session_cmds[]={
	{HFI2_CMD_OPEN,F_RESP|F_INTR,HFI2_PAYLOAD_U32},
	{HFI2_CMD_CLOSE,F_RESP|F_INTR|F_KEEP,HFI2_PAYLOAD_NONE},
	{HFI2_CMD_START,F_RESP|F_INTR,HFI2_PAYLOAD_NONE},
	{HFI2_CMD_STOP,F_RESP|F_INTR|F_KEEP,HFI2_PAYLOAD_NONE},
	{HFI2_CMD_DRAIN,F_RESP|F_INTR|F_KEEP,HFI2_PAYLOAD_NONE},
	{HFI2_CMD_PAUSE,F_RESP|F_INTR,HFI2_PAYLOAD_NONE},
	{HFI2_CMD_RESUME,F_RESP|F_INTR,HFI2_PAYLOAD_U32},
};

/*
 * Every command either side sends, with the payload it carries: the host's,
 * or none in the firmware's answer. CMD_BUFFER always carries its buffer.
 */
static const struct{uint32_t type,payload;}cmd_payloads[]={
	{HFI2_CMD_INIT,HFI2_PAYLOAD_U32},{HFI2_CMD_POWER_COLLAPSE,HFI2_PAYLOAD_NONE},
	{HFI2_CMD_OPEN,HFI2_PAYLOAD_U32},{HFI2_CMD_CLOSE,HFI2_PAYLOAD_NONE},
	{HFI2_CMD_START,HFI2_PAYLOAD_NONE},{HFI2_CMD_STOP,HFI2_PAYLOAD_NONE},
	{HFI2_CMD_DRAIN,HFI2_PAYLOAD_NONE},{HFI2_CMD_RESUME,HFI2_PAYLOAD_U32},
	{HFI2_CMD_BUFFER,HFI2_PAYLOAD_STRUCTURE},{HFI2_CMD_SUBSCRIBE_MODE,HFI2_PAYLOAD_U32_ARRAY},
	{HFI2_CMD_SETTINGS_CHANGE,HFI2_PAYLOAD_NONE},{HFI2_CMD_PAUSE,HFI2_PAYLOAD_NONE},
};

static const uint32_t session_errors[]={
	HFI2_ERROR_UNKNOWN_SESSION,HFI2_ERROR_MAX_SESSIONS,HFI2_ERROR_FATAL,HFI2_ERROR_INVALID_STATE,
	HFI2_ERROR_INSUFFICIENT_RESOURCES,HFI2_ERROR_BUFFER_NOT_SET,HFI2_ERROR_STREAM_UNSUPPORTED,
};

/* Linux iris knows one system error, the watchdog (iris_hfi_gen2_defines.h). */
static const uint32_t sys_errors[]={
	HFI2_SYS_ERROR_WD_TIMEOUT,
};

static const uint32_t infos[]={
	HFI2_INFO_UNSUPPORTED,HFI2_INFO_DATA_CORRUPT,HFI2_INFO_BUFFER_OVERFLOW,HFI2_INFO_DRAIN_LAST,HFI2_INFO_PSC_LAST,
};

static bool listed(const uint32_t*ids,size_t n,uint32_t id){
	for(size_t i=0;i<n;i++)if(ids[i]==id)return true;
	return false;
}

/* Payload widths, by kind. */
enum{K_NONE,K_32,K_64,K_ARRAY,K_BYTES,K_OTHER};

static unsigned payload_kind(uint32_t payload){
	switch(payload){
		case HFI2_PAYLOAD_NONE:return K_NONE;
		case HFI2_PAYLOAD_U32:case HFI2_PAYLOAD_S32:case HFI2_PAYLOAD_Q16:
		case HFI2_PAYLOAD_U32_ENUM:case HFI2_PAYLOAD_32_PACKED:return K_32;
		case HFI2_PAYLOAD_U64:case HFI2_PAYLOAD_S64:case HFI2_PAYLOAD_64_PACKED:return K_64;
		case HFI2_PAYLOAD_U32_ARRAY:case HFI2_PAYLOAD_S32_ARRAY:return K_ARRAY;
		case HFI2_PAYLOAD_STRUCTURE:case HFI2_PAYLOAD_BLOB:case HFI2_PAYLOAD_STRING:return K_BYTES;
		default:return K_OTHER;
	}
}

uint32_t hfi2_prop_payload(uint32_t prop){
	for(size_t i=0;i<ARRAY_SIZE(props);i++)if(props[i].prop==prop)return props[i].payload;
	return HFI2_PAYLOAD_NONE;
}

int hfi2_begin(void*buf,size_t cap,uint32_t session_id,uint32_t header_id){
	if(!buf)return EINVAL;
	if(cap<sizeof(hfi2_header))return ENOSPC;
	*(hfi2_header*)buf=(hfi2_header){.size=sizeof(hfi2_header),.session_id=session_id,.header_id=header_id};
	return 0;
}

int hfi2_append(void*buf,size_t cap,const hfi2_packet*tmpl,const void*payload,size_t bytes){
	hfi2_header*hdr=buf;
	hfi2_packet*pkt;
	size_t size;
	if(!buf||!tmpl||(bytes&&!payload)||bytes>VCODEC_PKT_MAX)return EINVAL;
	size=round_up(sizeof(*pkt)+bytes,4);
	if(hdr->size<sizeof(*hdr)||hdr->size>cap||cap-hdr->size<size||hdr->size+size>VCODEC_PKT_MAX)return ENOSPC;
	pkt=(hfi2_packet*)((uint8_t*)buf+hdr->size);
	*pkt=*tmpl;
	pkt->size=(uint32_t)size;
	memset(pkt->reserved,0,sizeof(pkt->reserved));
	if(bytes)memcpy(pkt+1,payload,bytes);
	memset((uint8_t*)(pkt+1)+bytes,0,size-sizeof(*pkt)-bytes);
	hdr->size+=(uint32_t)size;
	hdr->num_packets++;
	return 0;
}

/* A message of one packet; nothing is written when it does not fit. */
static int single(void*buf,size_t cap,uint32_t session_id,uint32_t header_id,
	const hfi2_packet*tmpl,const void*payload,size_t bytes){
	if(!buf||(bytes&&!payload))return EINVAL;
	if(cap<sizeof(hfi2_header)+round_up(sizeof(hfi2_packet)+bytes,4))return ENOSPC;
	hfi2_begin(buf,cap,session_id,header_id);
	return hfi2_append(buf,cap,tmpl,payload,bytes);
}

int iris_hfi_gen2_image_version(void*buf,size_t size,uint32_t header_id,uint32_t packet_id){
	const hfi2_packet pkt={
		.type=HFI2_PROP_IMAGE_VERSION,.packet_id=packet_id,
		.flags=HFI2_HOST_GET_PROPERTY|F_RESP|F_INTR,
	};
	return single(buf,size,0,header_id,&pkt,NULL,0);
}

int hfi2_cmd_sys_init(void*buf,size_t cap,uint32_t header_id,uint32_t packet_id){
	const uint32_t arch=HFI2_VIDEO_ARCH_LX;
	const hfi2_packet pkt={
		.type=HFI2_CMD_INIT,.flags=F_RESP|F_INTR|F_KEEP,
		.payload_info=HFI2_PAYLOAD_U32,.packet_id=packet_id,
	};
	return single(buf,cap,0,header_id,&pkt,&arch,sizeof(arch));
}

int hfi2_cmd_power_collapse(void*buf,size_t cap,uint32_t header_id,uint32_t packet_id){
	const hfi2_packet pkt={.type=HFI2_CMD_POWER_COLLAPSE,.packet_id=packet_id};
	return single(buf,cap,0,header_id,&pkt,NULL,0);
}

int hfi2_cmd_session(void*buf,size_t cap,const hfi2_ids*ids,uint32_t type,uint32_t port,uint32_t arg){
	hfi2_packet pkt={.type=type,.port=port};
	uint32_t session_id;
	size_t i;
	if(!ids||!ids->session_id||port>HFI2_PORT_RAW)return EINVAL;
	for(i=0;i<ARRAY_SIZE(session_cmds)&&session_cmds[i].type!=type;i++);
	if(i==ARRAY_SIZE(session_cmds))return EINVAL;
	if(type==HFI2_CMD_RESUME&&arg!=HFI2_CMD_SETTINGS_CHANGE&&arg!=HFI2_CMD_DRAIN)return EINVAL;
	pkt.flags=session_cmds[i].flags;
	pkt.payload_info=session_cmds[i].payload;
	pkt.packet_id=ids->packet_id;
	session_id=ids->session_id;
	if(type==HFI2_CMD_OPEN){
		/* The session does not exist yet: the header is the system's. */
		arg=session_id;
		session_id=0;
	}
	return single(buf,cap,session_id,ids->header_id,&pkt,&arg,pkt.payload_info?sizeof(arg):0);
}

int hfi2_cmd_buffer(void*buf,size_t cap,const hfi2_ids*ids,uint32_t port,const hfi2_buffer*b){
	hfi2_packet pkt={
		.type=HFI2_CMD_BUFFER,.port=port,.payload_info=HFI2_PAYLOAD_STRUCTURE,
		.flags=F_INTR,
	};
	if(!ids||!ids->session_id||!b||port>HFI2_PORT_RAW)return EINVAL;
	/* A release is answered once the firmware lets go of the buffer. */
	if(b->flags&HFI2_BUF_HOST_RELEASE)pkt.flags|=F_RESP;
	pkt.packet_id=ids->packet_id;
	return single(buf,cap,ids->session_id,ids->header_id,&pkt,b,sizeof(*b));
}

int hfi2_cmd_subscribe(void*buf,size_t cap,const hfi2_ids*ids,uint32_t port,uint32_t mode,
	const uint32_t*list,unsigned n){
	uint32_t payload[32];
	hfi2_packet pkt={
		.type=HFI2_CMD_SUBSCRIBE_MODE,.port=port,.payload_info=HFI2_PAYLOAD_U32_ARRAY,
		.flags=F_RESP|F_INTR,
	};
	if(!ids||!ids->session_id||port>HFI2_PORT_RAW||(n&&!list)||n>=ARRAY_SIZE(payload))return EINVAL;
	if(mode!=HFI2_MODE_PORT_SETTINGS_CHANGE&&mode!=HFI2_MODE_PROPERTY)return EINVAL;
	payload[0]=mode;
	if(n)memcpy(payload+1,list,n*sizeof(*list));
	pkt.packet_id=ids->packet_id;
	return single(buf,cap,ids->session_id,ids->header_id,&pkt,payload,(n+1)*sizeof(*payload));
}

int hfi2_cmd_property(void*buf,size_t cap,const hfi2_ids*ids,uint32_t prop,uint32_t port,
	const uint32_t*value,unsigned n){
	hfi2_packet pkt={.type=prop,.port=port};
	if(!ids||!value||port>HFI2_PORT_RAW)return EINVAL;
	pkt.payload_info=hfi2_prop_payload(prop);
	switch(payload_kind(pkt.payload_info)){
		case K_32:if(n!=1)return EINVAL;break;
		case K_64:if(n!=2)return EINVAL;break;
		case K_ARRAY:if(!n||n>32)return EINVAL;break;
		default:return EINVAL;
	}
	pkt.packet_id=ids->packet_id;
	return single(buf,cap,ids->session_id,ids->header_id,&pkt,value,n*sizeof(*value));
}

int hfi2_check_msg(const void*msg,size_t bytes){
	const hfi2_header*hdr=msg;
	const uint8_t*p=msg;
	size_t at=sizeof(*hdr);
	uint32_t count=0;
	if(!msg)return EINVAL;
	if(bytes<sizeof(*hdr)||hdr->size!=bytes)return EPROTO;
	while(at<bytes){
		const hfi2_packet*pkt=(const hfi2_packet*)(p+at);
		if(bytes-at<sizeof(*pkt)||pkt->size<sizeof(*pkt)||pkt->size>bytes-at)return EPROTO;
		/* The next packet header must stay dword aligned. */
		if(pkt->size%4&&pkt->size!=bytes-at)return EPROTO;
		at+=pkt->size;
		count++;
	}
	return count==hdr->num_packets?0:EPROTO;
}

const hfi2_packet*hfi2_packet_at(const void*msg,size_t bytes,size_t*offset){
	const hfi2_packet*pkt;
	if(!msg||!offset||*offset<sizeof(hfi2_header)||*offset>=bytes||bytes-*offset<sizeof(*pkt))return NULL;
	pkt=(const hfi2_packet*)((const uint8_t*)msg+*offset);
	*offset+=pkt->size;
	return pkt;
}

/* Whether a payload of this type and size is whole: none is empty, numbers exact, the rest present. */
static bool payload_fits(uint32_t payload,size_t have){
	switch(payload_kind(payload)){
		case K_NONE:return !have;
		case K_32:return have==4;
		case K_64:return have==8;
		case K_ARRAY:return have&&!(have%4);
		case K_BYTES:return have!=0;
		default:return false;
	}
}

/*
 * One packet against the schema of its type, before anything reads it: a
 * known id, exactly the payload type that id is sent with (or none where
 * the answer has none), that payload whole, a port, the known flags and
 * zeroed reserved words. Anything else is EPROTO, which the transport
 * takes as a system error (design §5.2, §8).
 */
int hfi2_check_packet(const hfi2_packet*pkt){
	uint32_t payload,want=HFI2_PAYLOAD_NONE;
	size_t have,i;
	bool none_ok=false,ok;
	if(!pkt)return EINVAL;
	if(pkt->size<sizeof(*pkt))return EPROTO;
	have=pkt->size-sizeof(*pkt);
	payload=pkt->payload_info;
	if(pkt->port>HFI2_PORT_RAW||pkt->flags&~0xfU||pkt->reserved[0]||pkt->reserved[1])return EPROTO;
	switch(HFI2_TYPE_CLASS(pkt->type)){
		case HFI2_CLASS_CMD:
			for(i=0;i<ARRAY_SIZE(cmd_payloads)&&cmd_payloads[i].type!=pkt->type;i++);
			if(i==ARRAY_SIZE(cmd_payloads))return EPROTO;
			want=cmd_payloads[i].payload;
			none_ok=pkt->type!=HFI2_CMD_BUFFER;
			ok=payload==want||(none_ok&&payload==HFI2_PAYLOAD_NONE);
			break;
		case HFI2_CLASS_PROP:
			for(i=0;i<ARRAY_SIZE(props)&&props[i].prop!=pkt->type;i++);
			if(i==ARRAY_SIZE(props))return EPROTO;
			/* A get, or an answer without success, carries no value. */
			none_ok=pkt->flags&(HFI2_HOST_GET_PROPERTY|HFI2_FW_SESSION_ERROR)||!(pkt->flags&HFI2_FW_SUCCESS);
			ok=payload==props[i].payload||(none_ok&&payload==HFI2_PAYLOAD_NONE);
			break;
		case HFI2_CLASS_SESSION_ERROR:
			if(!listed(session_errors,ARRAY_SIZE(session_errors),pkt->type))return EPROTO;
			/* An error may name its cause. */
			ok=payload==HFI2_PAYLOAD_NONE||payload==HFI2_PAYLOAD_U32||payload==HFI2_PAYLOAD_STRING;
			break;
		case HFI2_CLASS_SYSTEM_ERROR:
			if(!listed(sys_errors,ARRAY_SIZE(sys_errors),pkt->type))return EPROTO;
			ok=payload==HFI2_PAYLOAD_NONE||payload==HFI2_PAYLOAD_U32||payload==HFI2_PAYLOAD_STRING;
			break;
		case HFI2_CLASS_INFO:
			if(!listed(infos,ARRAY_SIZE(infos),pkt->type))return EPROTO;
			ok=payload==HFI2_PAYLOAD_NONE||payload==HFI2_PAYLOAD_U32;
			break;
		default:
			return EPROTO;
	}
	if(!ok||!payload_fits(payload,have))return EPROTO;
	if(payload==HFI2_PAYLOAD_STRUCTURE&&have<sizeof(hfi2_buffer))return EPROTO;
	return 0;
}

const void*hfi2_payload(const hfi2_packet*pkt,size_t*bytes){
	if(bytes)*bytes=0;
	if(!pkt||pkt->size<=sizeof(*pkt))return NULL;
	if(bytes)*bytes=pkt->size-sizeof(*pkt);
	return pkt+1;
}

/* Transport side (design §6): system commands, and messages taken from the queue. */

static int sys_call(vcodec_core*core,uint32_t type,int(*build)(void*,size_t,uint32_t,uint32_t)){
	uint32_t buf[32];
	uint32_t id=vcodec_hfi_next_id(core);
	vcodec_hfi_wait w;
	int r;
	if((r=build(buf,sizeof(buf),id,id)))return r;
	vcodec_hfi_wait_init(&w,0,type,VCODEC_PORT_ANY,id);
	return vcodec_hfi_call(core,&w,buf,((hfi2_header*)buf)->size);
}

static int gen2_sys_init(vcodec_core*core){
	return sys_call(core,HFI2_CMD_INIT,hfi2_cmd_sys_init);
}

static int gen2_sys_image_version(vcodec_core*core){
	return sys_call(core,HFI2_PROP_IMAGE_VERSION,iris_hfi_gen2_image_version);
}

static int gen2_sys_power_collapse(vcodec_core*core){
	uint32_t buf[16];
	uint32_t id=vcodec_hfi_next_id(core);
	int r;
	/* Not answered: the firmware signals readiness in a register (work package F). */
	if((r=hfi2_cmd_power_collapse(buf,sizeof(buf),id,id)))return r;
	return vcodec_hfi_send(core,buf,((hfi2_header*)buf)->size);
}

/* A waiter waits for its command's own type (or the property asked for). */
static const char*gen2_cmd_name(uint32_t waited){
	switch(waited){
		case HFI2_CMD_INIT:return "INIT";
		case HFI2_CMD_POWER_COLLAPSE:return "POWER_COLLAPSE";
		case HFI2_CMD_OPEN:return "OPEN";
		case HFI2_CMD_CLOSE:return "CLOSE";
		case HFI2_CMD_START:return "START";
		case HFI2_CMD_STOP:return "STOP";
		case HFI2_CMD_DRAIN:return "DRAIN";
		case HFI2_CMD_RESUME:return "RESUME";
		case HFI2_CMD_BUFFER:return "BUFFER";
		case HFI2_CMD_SUBSCRIBE_MODE:return "SUBSCRIBE_MODE";
		case HFI2_CMD_SETTINGS_CHANGE:return "SETTINGS_CHANGE";
		case HFI2_CMD_PAUSE:return "PAUSE";
		case HFI2_PROP_IMAGE_VERSION:return "IMAGE_VERSION";
		default:return NULL;
	}
}

/* The version string, NULs and control bytes turned into spaces. */
static void store_version(vcodec_core*core,const hfi2_packet*pkt){
	size_t n;
	const void*s=hfi2_payload(pkt,&n);
	if(s)vcodec_hfi_store_version(core,s,n);
}

static int response_result(const hfi2_packet*pkt){
	if(pkt->flags&(HFI2_FW_SESSION_ERROR|HFI2_FW_SYSTEM_ERROR))return EIO;
	if(HFI2_TYPE_CLASS(pkt->type)==HFI2_CLASS_PROP)return hfi2_payload(pkt,NULL)?0:EIO;
	return pkt->flags&HFI2_FW_SUCCESS?0:EIO;
}

static int gen2_parse_msg(vcodec_core*core,const void*msg,size_t size){
	const hfi2_header*hdr=msg;
	const hfi2_packet*pkt;
	size_t at;
	int r;
	if((r=hfi2_check_msg(msg,size)))return r;
	for(at=sizeof(*hdr);(pkt=hfi2_packet_at(msg,size,&at));){
		if((r=hfi2_check_packet(pkt)))return r;
		/* A system error anywhere stops the whole message (design §8). */
		if(pkt->flags&HFI2_FW_SYSTEM_ERROR||HFI2_TYPE_CLASS(pkt->type)==HFI2_CLASS_SYSTEM_ERROR)return EIO;
	}
	for(at=sizeof(*hdr);(pkt=hfi2_packet_at(msg,size,&at));){
		uint32_t class=HFI2_TYPE_CLASS(pkt->type);
		vcodec_hfi_resp resp={
			.session_id=hdr->session_id,.type=pkt->type,.port=pkt->port,.packet_id=pkt->packet_id,
			.pkt=pkt,.size=pkt->size,
		};
		if(hdr->session_id&&(class==HFI2_CLASS_SESSION_ERROR||pkt->flags&HFI2_FW_SESSION_ERROR)&&
		   class!=HFI2_CLASS_CMD&&class!=HFI2_CLASS_PROP){
			vcodec_hfi_fail_session(core,hdr->session_id,EIO);
			continue;
		}
		if(class!=HFI2_CLASS_CMD&&class!=HFI2_CLASS_PROP)continue;
		resp.result=response_result(pkt);
		if(pkt->type==HFI2_CMD_BUFFER&&pkt->payload_info==HFI2_PAYLOAD_STRUCTURE){
			size_t n;
			const void*payload=hfi2_payload(pkt,&n);
			hfi2_buffer b;
			if(payload&&n>=sizeof(b)){
				memcpy(&b,payload,sizeof(b));
				if(b.flags&HFI2_BUF_FW_RELEASE_DONE)resp.released=b.base_address;
			}
		}
		if(!hdr->session_id&&pkt->type==HFI2_PROP_IMAGE_VERSION&&!resp.result)store_version(core,pkt);
		vcodec_hfi_complete(core,&resp);
	}
	/* The session sees all of its messages, answers included (work package D). */
	if(hdr->session_id)vcodec_hfi_session_msg(core,hdr->session_id,msg,size);
	return 0;
}

/* One debug packet as text: the header, one marker byte, then the line. */
static const char*gen2_debug_text(void*pkt,size_t size){
	const hfi2_debug_header*hdr=pkt;
	if(size<=sizeof(*hdr)+1||hdr->size!=size)return NULL;
	/* The transport's buffer has room past the packet for the terminator. */
	((char*)pkt)[size]=0;
	return vcodec_hfi_clean_text((char*)pkt+sizeof(*hdr)+1);
}

/* Session side (design §6, §7.2): what the decode path sends. */

static uint32_t gen2_codec(const vcodec_inst*inst){
	static const struct{const char*name;uint32_t dec,enc;}map[]={
		{"h264",HFI2_CODEC_DECODE_AVC,HFI2_CODEC_ENCODE_AVC},
		{"hevc",HFI2_CODEC_DECODE_HEVC,HFI2_CODEC_ENCODE_HEVC},
		{"vp9",HFI2_CODEC_DECODE_VP9,0},
		{"av1",HFI2_CODEC_DECODE_AV1,0},
	};
	if(!inst->codec)return 0;
	for(size_t i=0;i<ARRAY_SIZE(map);i++)if(!strcmp(map[i].name,inst->codec))
		return inst->direction==VCODEC_ENCODE?map[i].enc:map[i].dec;
	return 0;
}

static const uint32_t gen2_props[]={
	[VCODEC_PROP_COLOR_FORMAT]=HFI2_PROP_COLOR_FORMAT,
	[VCODEC_PROP_RESOLUTION]=HFI2_PROP_BITSTREAM_RESOLUTION,
	[VCODEC_PROP_STRIDE_SCANLINE]=HFI2_PROP_LINEAR_STRIDE_SCANLINE,
	[VCODEC_PROP_CROP]=HFI2_PROP_CROP_OFFSETS,
	[VCODEC_PROP_PROFILE]=HFI2_PROP_PROFILE,
	[VCODEC_PROP_LEVEL]=HFI2_PROP_LEVEL,
	[VCODEC_PROP_TIER]=HFI2_PROP_TIER,
	[VCODEC_PROP_STAGE]=HFI2_PROP_STAGE,
	[VCODEC_PROP_PIPE]=HFI2_PROP_PIPE,
	[VCODEC_PROP_FRAME_RATE]=HFI2_PROP_FRAME_RATE,
	[VCODEC_PROP_BIT_DEPTH]=HFI2_PROP_LUMA_CHROMA_BIT_DEPTH,
	[VCODEC_PROP_CODED_FRAMES]=HFI2_PROP_CODED_FRAMES,
	[VCODEC_PROP_MIN_OUTPUT_COUNT]=HFI2_PROP_BUFFER_FW_MIN_OUTPUT_COUNT,
	[VCODEC_PROP_POC]=HFI2_PROP_PIC_ORDER_CNT_TYPE,
	[VCODEC_PROP_COLOR_INFO]=HFI2_PROP_SIGNAL_COLOR_INFO,
	[VCODEC_PROP_DECODE_ORDER]=HFI2_PROP_DECODE_ORDER_OUTPUT,
	[VCODEC_PROP_DEFAULT_HEADER]=HFI2_PROP_DEC_DEFAULT_HEADER,
	[VCODEC_PROP_OPB_ENABLE]=HFI2_PROP_OPB_ENABLE,
	[VCODEC_PROP_COMV_COUNT]=HFI2_PROP_COMV_BUFFER_COUNT,
	[VCODEC_PROP_HOST_MAX_COUNT]=HFI2_PROP_BUFFER_HOST_MAX_COUNT,
	[VCODEC_PROP_PICTURE_TYPE]=HFI2_PROP_PICTURE_TYPE,
	[VCODEC_PROP_NO_OUTPUT]=HFI2_PROP_NO_OUTPUT,
	[VCODEC_PROP_BITRATE]=HFI2_PROP_TOTAL_BITRATE,
	[VCODEC_PROP_RATE_CONTROL]=HFI2_PROP_RATE_CONTROL,
	[VCODEC_PROP_GOP]=HFI2_PROP_MAX_GOP_FRAMES,
	[VCODEC_PROP_REQUEST_KEYFRAME]=HFI2_PROP_REQUEST_SYNC_FRAME,
	[VCODEC_PROP_RAW_RESOLUTION]=HFI2_PROP_RAW_RESOLUTION,
	[VCODEC_PROP_HEADER_MODE]=HFI2_PROP_SEQ_HEADER_MODE,
	/* Linux iris_set_ltr_count_gen2, iris_set_use_and_mark_ltr: one word each. */
	[VCODEC_PROP_LTR_COUNT]=HFI2_PROP_LTR_COUNT,
	[VCODEC_PROP_LTR_MARK]=HFI2_PROP_LTR_MARK,
	[VCODEC_PROP_LTR_USE]=HFI2_PROP_LTR_USE,
};

static uint32_t gen2_prop(vcodec_prop prop){
	return (unsigned)prop<ARRAY_SIZE(gen2_props)?gen2_props[prop]:0;
}

static hfi2_ids session_ids(vcodec_inst*inst){
	uint32_t id=vcodec_hfi_next_id(inst->core);
	return (hfi2_ids){.session_id=inst->session_id,.header_id=id,.packet_id=id};
}

/* Send a built message; wait for the answer of type when asked to. */
static int session_send(vcodec_inst*inst,const hfi2_ids*ids,const void*msg,uint32_t type,bool wait){
	vcodec_hfi_wait w;
	if(!wait)return vcodec_hfi_session_send(inst->core,inst->session_id,msg,((const hfi2_header*)msg)->size);
	vcodec_hfi_wait_init(&w,inst->session_id,type,VCODEC_PORT_ANY,ids->packet_id);
	return vcodec_hfi_call(inst->core,&w,msg,((const hfi2_header*)msg)->size);
}

static int session_cmd(vcodec_inst*inst,uint32_t type,unsigned port,uint32_t arg,bool wait){
	uint32_t buf[32];
	hfi2_ids ids;
	int r;
	if(!inst||!inst->core||!inst->session_id)return EINVAL;
	ids=session_ids(inst);
	if((r=hfi2_cmd_session(buf,sizeof(buf),&ids,type,port,arg)))return r;
	return session_send(inst,&ids,buf,type,wait);
}

static int set_prop(vcodec_inst*inst,unsigned port,uint32_t prop,const uint32_t*value,unsigned n){
	uint32_t buf[48];
	hfi2_ids ids=session_ids(inst);
	int r;
	if((r=hfi2_cmd_property(buf,sizeof(buf),&ids,prop,port,value,n)))return r;
	return session_send(inst,&ids,buf,prop,false);
}

static int gen2_session_open(vcodec_inst*inst){
	static const uint32_t no_default_header=0;
	uint32_t codec;
	int r;
	if(!inst||!inst->core||!inst->session_id||!(codec=gen2_codec(inst)))return EINVAL;
	if((r=session_cmd(inst,HFI2_CMD_OPEN,VCODEC_PORT_NONE,0,true)))return r;
	if((r=set_prop(inst,VCODEC_PORT_NONE,HFI2_PROP_CODEC,&codec,1)))return r;
	if(inst->direction==VCODEC_DECODE)
		r=set_prop(inst,VCODEC_PORT_BITSTREAM,HFI2_PROP_DEC_DEFAULT_HEADER,&no_default_header,1);
	return r;
}

static int gen2_session_close(vcodec_inst*inst){
	return session_cmd(inst,HFI2_CMD_CLOSE,VCODEC_PORT_NONE,0,true);
}

static int gen2_session_start(vcodec_inst*inst,unsigned port){
	return session_cmd(inst,HFI2_CMD_START,port,0,true);
}

static int gen2_session_stop(vcodec_inst*inst,unsigned port){
	/* Answered once the firmware has handed back the port's buffers. */
	return session_cmd(inst,HFI2_CMD_STOP,port,0,true);
}

static int gen2_session_drain(vcodec_inst*inst){
	unsigned port=inst&&inst->direction==VCODEC_ENCODE?VCODEC_PORT_RAW:VCODEC_PORT_BITSTREAM;
	/* Answered only once drained, after the last frame: the session sees it. */
	return session_cmd(inst,HFI2_CMD_DRAIN,port,0,false);
}

static int gen2_session_resume(vcodec_inst*inst,unsigned port){
	return session_cmd(inst,HFI2_CMD_RESUME,port,HFI2_CMD_SETTINGS_CHANGE,true);
}

static int gen2_session_set_prop(vcodec_inst*inst,unsigned port,vcodec_prop prop,const uint32_t*value,unsigned n){
	uint32_t id=gen2_prop(prop);
	int r;
	if(!inst||!inst->core||!inst->session_id)return EINVAL;
	if(prop==VCODEC_PROP_PROFILE_LEVEL){
		/* Gen2 sets them one by one. */
		if(n!=2||!value)return EINVAL;
		if((r=set_prop(inst,port,HFI2_PROP_PROFILE,value,1)))return r;
		return set_prop(inst,port,HFI2_PROP_LEVEL,value+1,1);
	}
	if(prop==VCODEC_PROP_QP_RANGE){
		/* One QP for I, P and B, all three enabled in the top byte (Linux iris_set_min_qp, iris_set_max_qp). */
		uint32_t lo,hi;
		if(n!=2||!value||value[0]>value[1]||value[1]>0xffU)return EINVAL;
		lo=value[0]|value[0]<<8|value[0]<<16|7U<<24;
		hi=value[1]|value[1]<<8|value[1]<<16|7U<<24;
		if((r=set_prop(inst,port,HFI2_PROP_MIN_QP_PACKED,&lo,1)))return r;
		return set_prop(inst,port,HFI2_PROP_MAX_QP_PACKED,&hi,1);
	}
	if(prop==VCODEC_PROP_FRAME_QP){
		/* I, P, B packed by bytes, all enabled (Linux iris_set_frame_qp). */
		uint32_t qp;
		if(n!=3||!value||value[0]>0xffU||value[1]>0xffU||value[2]>0xffU)return EINVAL;
		qp=value[0]|value[1]<<8|value[2]<<16|7U<<24;
		return set_prop(inst,port,HFI2_PROP_QP_PACKED,&qp,1);
	}
	if(prop==VCODEC_PROP_REQUEST_KEYFRAME){
		/* With its parameter sets, so the frame decodes on its own (Linux iris_set_req_sync_frame). */
		static const uint32_t with_headers=HFI2_SYNC_FRAME_WITH_PREFIX_SEQ_HDR;
		return set_prop(inst,port,id,&with_headers,1);
	}
	if(!id)return (unsigned)prop<VCODEC_PROP_COUNT?ENOTSUP:EINVAL;
	return set_prop(inst,port,id,value,n);
}

static int gen2_session_subscribe(vcodec_inst*inst,unsigned port,bool settings_change,const vcodec_prop*props,unsigned n){
	uint32_t ids_list[31],buf[64];
	hfi2_ids ids;
	int r;
	if(!inst||!inst->core||!inst->session_id||(n&&!props)||n>ARRAY_SIZE(ids_list))return EINVAL;
	for(unsigned i=0;i<n;i++)if(!(ids_list[i]=gen2_prop(props[i])))return EINVAL;
	ids=session_ids(inst);
	if((r=hfi2_cmd_subscribe(buf,sizeof(buf),&ids,port,
		settings_change?HFI2_MODE_PORT_SETTINGS_CHANGE:HFI2_MODE_PROPERTY,ids_list,n)))return r;
	return session_send(inst,&ids,buf,HFI2_CMD_SUBSCRIBE_MODE,true);
}

/* Buffer kind -> gen2 type, and the port it belongs to per direction (Linux iris). */
static const struct{uint32_t type;uint8_t dec,enc;}gen2_bufs[]={
	[VCODEC_BUF_BITSTREAM]={HFI2_BUFFER_BITSTREAM,VCODEC_PORT_BITSTREAM,VCODEC_PORT_BITSTREAM},
	[VCODEC_BUF_RAW]={HFI2_BUFFER_RAW,VCODEC_PORT_RAW,VCODEC_PORT_RAW},
	[VCODEC_BUF_DPB]={HFI2_BUFFER_DPB,VCODEC_PORT_RAW,VCODEC_PORT_BITSTREAM},
	[VCODEC_BUF_BIN]={HFI2_BUFFER_BIN,VCODEC_PORT_BITSTREAM,VCODEC_PORT_BITSTREAM},
	[VCODEC_BUF_LINE]={HFI2_BUFFER_LINE,VCODEC_PORT_BITSTREAM,VCODEC_PORT_BITSTREAM},
	[VCODEC_BUF_ARP]={HFI2_BUFFER_ARP,VCODEC_PORT_NONE,VCODEC_PORT_NONE},
	[VCODEC_BUF_COMV]={HFI2_BUFFER_COMV,VCODEC_PORT_BITSTREAM,VCODEC_PORT_BITSTREAM},
	[VCODEC_BUF_NON_COMV]={HFI2_BUFFER_NON_COMV,VCODEC_PORT_BITSTREAM,VCODEC_PORT_BITSTREAM},
	[VCODEC_BUF_PERSIST]={HFI2_BUFFER_PERSIST,VCODEC_PORT_NONE,VCODEC_PORT_NONE},
	[VCODEC_BUF_VPSS]={HFI2_BUFFER_VPSS,VCODEC_PORT_RAW,VCODEC_PORT_RAW},
	[VCODEC_BUF_PARTIAL]={HFI2_BUFFER_PARTIAL_DATA,VCODEC_PORT_BITSTREAM,VCODEC_PORT_BITSTREAM},
	/* The encoder's reconstruction buffers travel as a DPB (iris_hfi_gen2_get_buffer_type). */
	[VCODEC_BUF_SCRATCH_2]={HFI2_BUFFER_DPB,VCODEC_PORT_BITSTREAM,VCODEC_PORT_BITSTREAM},
};

static int gen2_session_queue(vcodec_inst*inst,const vcodec_hfi_buf*b){
	uint32_t buf[48];
	hfi2_buffer hb;
	hfi2_ids ids;
	unsigned port;
	int r;
	if(!inst||!inst->core||!inst->session_id||!b||b->type>=ARRAY_SIZE(gen2_bufs)||!gen2_bufs[b->type].type)return EINVAL;
	port=inst->direction==VCODEC_ENCODE?gen2_bufs[b->type].enc:gen2_bufs[b->type].dec;
	hb=(hfi2_buffer){
		.type=gen2_bufs[b->type].type,.index=b->index,.base_address=b->iova,
		.buffer_size=b->size,.data_offset=b->data_offset,.data_size=b->data_size,
		.timestamp=b->timestamp,.flags=HFI2_BUF_HOST_CB_NON_SECURE,
	};
	if(b->flags&VCODEC_BUF_F_RELEASE)hb.flags|=HFI2_BUF_HOST_RELEASE;
	if(b->flags&VCODEC_BUF_F_READONLY)hb.flags|=HFI2_BUF_HOST_READONLY;
	if(b->flags&VCODEC_BUF_F_CODEC_CONFIG)hb.flags|=HFI2_BUF_HOST_CODEC_CONFIG;
	ids=session_ids(inst);
	if((r=hfi2_cmd_buffer(buf,sizeof(buf),&ids,port,&hb)))return r;
	/* Buffers come back in messages to the session; a release is waited for, it frees the buffer. */
	if(!(b->flags&VCODEC_BUF_F_RELEASE))return session_send(inst,&ids,buf,HFI2_CMD_BUFFER,false);
	vcodec_hfi_wait w;
	vcodec_hfi_wait_init(&w,inst->session_id,HFI2_CMD_BUFFER,VCODEC_PORT_ANY,ids.packet_id);
	w.released=b->iova;
	return vcodec_hfi_call(inst->core,&w,buf,((const hfi2_header*)buf)->size);
}

static int gen2_session_flush(vcodec_inst*inst){
	int r=session_cmd(inst,HFI2_CMD_STOP,VCODEC_PORT_BITSTREAM,0,true),e;
	if((e=session_cmd(inst,HFI2_CMD_STOP,VCODEC_PORT_RAW,0,true))&&!r)r=e;
	return r;
}

static int gen2_session_continue(vcodec_inst*inst){
	/*
	 * DRAIN_LAST pauses the output port: the frames' for a decoder, the
	 * bitstream's for an encoder (Linux iris_inst_sub_state_change_drain_last
	 * sets OUTPUT_PAUSE, iris_*_start_cmd resumes that port).
	 */
	unsigned port=inst&&inst->direction==VCODEC_ENCODE?VCODEC_PORT_BITSTREAM:VCODEC_PORT_RAW;
	return session_cmd(inst,HFI2_CMD_RESUME,port,HFI2_CMD_DRAIN,true);
}

static int gen2_session_requirements(vcodec_inst*inst,vcodec_buf_req*req,unsigned max,unsigned*count){
	(void)inst;(void)req;(void)max;(void)count;
	/* Gen2 sizes its buffers on the host (bufsize-gen2.c). */
	return ENOTSUP;
}

static vcodec_buf_kind gen2_kind(uint32_t type){
	static const struct{uint32_t type;vcodec_buf_kind kind;}map[]={
		{HFI2_BUFFER_BITSTREAM,VCODEC_BUF_BITSTREAM},{HFI2_BUFFER_RAW,VCODEC_BUF_RAW},
		{HFI2_BUFFER_DPB,VCODEC_BUF_DPB},{HFI2_BUFFER_BIN,VCODEC_BUF_BIN},{HFI2_BUFFER_LINE,VCODEC_BUF_LINE},
		{HFI2_BUFFER_ARP,VCODEC_BUF_ARP},{HFI2_BUFFER_COMV,VCODEC_BUF_COMV},{HFI2_BUFFER_NON_COMV,VCODEC_BUF_NON_COMV},
		{HFI2_BUFFER_PERSIST,VCODEC_BUF_PERSIST},{HFI2_BUFFER_VPSS,VCODEC_BUF_VPSS},
		{HFI2_BUFFER_PARTIAL_DATA,VCODEC_BUF_PARTIAL},
	};
	for(size_t i=0;i<ARRAY_SIZE(map);i++)if(map[i].type==type)return map[i].kind;
	return (vcodec_buf_kind)-1;
}

static bool prop_u32(const hfi2_packet*pkt,uint32_t*v){
	size_t n;
	const void*p=hfi2_payload(pkt,&n);
	if(!p||n<4)return false;
	memcpy(v,p,4);
	return true;
}

/*
 * A gen2 session message (Linux iris_hfi_gen2_handle_session_response):
 * the frame's information and the settings come as property and info
 * packets beside the buffer or the SETTINGS_CHANGE they belong to.
 */
static void gen2_session_events(vcodec_inst*inst,const void*msg,size_t size,
	void(*emit)(vcodec_inst*inst,const vcodec_event*ev)){
	const hfi2_header*hdr=msg;
	const hfi2_packet*pkt;
	vcodec_event settings={.kind=VCODEC_EV_SETTINGS,.sufficient=true};
	uint32_t frame=0,v;
	bool drain_last=false,last_seen=false,bad=false;
	size_t at;
	for(at=sizeof(*hdr);!bad&&(pkt=hfi2_packet_at(msg,size,&at));){
		/* Review M5: the properties a session message carries must carry their value. */
		switch(pkt->type){
			case HFI2_PROP_PICTURE_TYPE:case HFI2_PROP_BITSTREAM_RESOLUTION:
			case HFI2_PROP_BUFFER_FW_MIN_OUTPUT_COUNT:case HFI2_PROP_LUMA_CHROMA_BIT_DEPTH:
				if(!prop_u32(pkt,&v))bad=true;
				break;
			default:break;
		}
		if(bad)break;
		switch(pkt->type){
			case HFI2_PROP_PICTURE_TYPE:
				if(v&(HFI2_PICTURE_IDR|HFI2_PICTURE_I|HFI2_PICTURE_CRA|HFI2_PICTURE_BLA))frame|=VCODEC_EVF_KEY;
				if(v&HFI2_PICTURE_NOSHOW)frame|=VCODEC_EVF_NOSHOW;
				break;
			case HFI2_INFO_DATA_CORRUPT:case HFI2_INFO_BUFFER_OVERFLOW:frame|=VCODEC_EVF_CORRUPT;break;
			case HFI2_INFO_DRAIN_LAST:drain_last=true;break;
			case HFI2_PROP_BITSTREAM_RESOLUTION:
				settings.width=v>>16;
				settings.height=v&0xffffU;
				break;
			case HFI2_PROP_BUFFER_FW_MIN_OUTPUT_COUNT:settings.min_buffers=v;break;
			case HFI2_PROP_LUMA_CHROMA_BIT_DEPTH:settings.bit_depth=v>>16;break;
			default:break;
		}
	}
	if(bad){
		vcodec_hfi_session_fault(inst->core,EPROTO);
		return;
	}
	for(at=sizeof(*hdr);(pkt=hfi2_packet_at(msg,size,&at));){
		uint32_t class=HFI2_TYPE_CLASS(pkt->type);
		if(class==HFI2_CLASS_SESSION_ERROR){
			emit(inst,&(vcodec_event){.kind=VCODEC_EV_ERROR,.error=EIO});
			continue;
		}
		if(pkt->type==HFI2_CMD_BUFFER&&pkt->payload_info==HFI2_PAYLOAD_STRUCTURE){
			hfi2_buffer b;
			vcodec_event ev={.kind=VCODEC_EV_BUFFER};
			memcpy(&b,hfi2_payload(pkt,NULL),sizeof(b));
			ev.buf=gen2_kind(b.type);
			ev.index=b.index;
			ev.iova=b.base_address;
			ev.data_offset=b.data_offset;
			ev.data_size=b.data_size;
			ev.timestamp=b.timestamp;
			if(b.flags&HFI2_BUF_FW_RELEASE_DONE)ev.flags|=VCODEC_EVF_RELEASED;
			/* The frame's information and the last flag ride on the output: frames decoded, bitstreams coded. */
			if(ev.buf==(inst->direction==VCODEC_ENCODE?VCODEC_BUF_BITSTREAM:VCODEC_BUF_RAW)){
				ev.flags|=frame;
				if(b.flags&HFI2_BUF_FW_LAST){
					ev.flags|=VCODEC_EVF_EOS;
					last_seen=true;
				}
				if(b.flags&HFI2_BUF_FW_PSC_LAST)ev.flags|=VCODEC_EVF_SEQ_LAST;
			}
			emit(inst,&ev);
			continue;
		}
		if(pkt->type==HFI2_CMD_SETTINGS_CHANGE&&pkt->port==HFI2_PORT_BITSTREAM&&settings.width&&settings.height)
			emit(inst,&settings);
		if(pkt->flags&HFI2_FW_SESSION_ERROR&&class==HFI2_CLASS_CMD&&pkt->type!=HFI2_CMD_BUFFER)
			emit(inst,&(vcodec_event){.kind=VCODEC_EV_ERROR,.error=EIO});
	}
	if(drain_last&&!last_seen)emit(inst,&(vcodec_event){.kind=VCODEC_EV_DRAIN_DONE});
}

const vcodec_hfi_ops vcodec_hfi_gen2_ops={
	.sys_init=gen2_sys_init,
	.sys_image_version=gen2_sys_image_version,
	.sys_power_collapse=gen2_sys_power_collapse,
	.cmd_name=gen2_cmd_name,
	.session_open=gen2_session_open,
	.session_close=gen2_session_close,
	.session_start=gen2_session_start,
	.session_stop=gen2_session_stop,
	.session_drain=gen2_session_drain,
	.session_resume=gen2_session_resume,
	.session_queue=gen2_session_queue,
	.session_set_prop=gen2_session_set_prop,
	.session_subscribe=gen2_session_subscribe,
	.session_flush=gen2_session_flush,
	.session_continue=gen2_session_continue,
	.session_requirements=gen2_session_requirements,
	.session_events=gen2_session_events,
	.parse_msg=gen2_parse_msg,
	.debug_text=gen2_debug_text,
};
