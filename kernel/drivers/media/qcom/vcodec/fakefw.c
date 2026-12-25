// SPDX-License-Identifier: GPL-2.0-only
/* Selftest firmware: HFI gen1 or gen2 over plain memory, driven by the doorbell. */
#include<defines.h>
#include<errno.h>
#include<stdlib.h>
#include<string.h>
#include"fakefw.h"
#include"hfi-gen1.h"
#include"hfi-gen2.h"
#include"bufsize.h"
#include<kernel/soc/iommu.h>

#define RULES 16U

/* Small rings: a few dozen messages each, so full queues are reachable. */
static const vcodec_queue_layout fake_layout2={
	.table_header=6*sizeof(uint32_t)+sizeof(uint64_t)+256,
	.queue_bytes=64U*1024U,
	.doorbell_on_rx_req=false,
};

static const vcodec_queue_layout fake_layout1={
	.table_header=6*sizeof(uint32_t),
	.queue_bytes=64U*1024U,
	.doorbell_on_rx_req=true,
};

/*
 * Decoder simulation (vcodec_fakefw_decoder): every bitstream decodes to
 * one frame of fw->stream, the first and each changed size announced as a
 * settings change before any frame of it; frames go out as output buffers
 * come in; a drain ends with an empty last frame; a stop or flush hands
 * every buffer back before its answer. hold keeps them all, as a firmware
 * that stalls would. An encoder session (vcodec_fakefw_encoder) turns each
 * raw frame into one coded frame of enc_bytes, a key frame first and after
 * each request, and gives the raw frame back at once.
 */
#define FAKE_SESSIONS 4U
#define FAKE_BUFS 64U

typedef struct fake_buf{
	uint32_t index,size,flags;
	uint64_t addr,ts;
}fake_buf;

typedef struct fake_session{
	uint32_t id;
	bool used,announced,output_running,waiting,drain;
	uint32_t width,height;		/* last announced */
	uint32_t host_width,host_height;	/* gen1: what the host set on OUTPUT2 */
	fake_buf in[FAKE_BUFS],out[FAKE_BUFS],dpb[FAKE_BUFS];
	unsigned nin,nout,ndpb;
	uint64_t decoded[FAKE_BUFS];
	unsigned ndecoded;
	bool first_frame_sent;
	bool enc,force_key;		/* an encoder; a key frame was asked for */
	uint32_t ltr_count;		/* long-term references the host set */
	bool out_paused;		/* gen2: the drain ended, the output port waits for RESUME */
}fake_session;

typedef struct fake_dec{
	bool on,hold;
	uint32_t width,height,frame_bytes;
	uint32_t enc_bytes,enc_out_req;	/* encoder: a coded frame; gen1: the OUTPUT size it asks for */
	bool enc_overflow;		/* the next coded frame overflows its slot */
	uint32_t info_next;		/* gen2: an information packet the next buffer message carries */
	bool lose_release;		/* gen2: see vcodec_fakefw_lose_release */
	uint64_t unreleased;
	uint32_t scratch_size,scratch_count;	/* gen1: see vcodec_fakefw_scratch, 0 for the usual */
	fake_session s[FAKE_SESSIONS];
}fake_dec;

#define FAKE_MAPS 256U

typedef struct fake_mapping{
	uint64_t iova;
	size_t span;
	unsigned prot;
	bool live;
}fake_mapping;

struct vcodec_fakefw{
	vcodec_core*core;
	bool gen1;
	spinlock lock;		/* message and debug queue writes */
	struct{
		uint32_t type;
		vcodec_fakefw_action action;
		unsigned times;
	}rules[RULES];
	vcodec_fakefw_cmd log[VCODEC_FAKEFW_LOG];
	unsigned count;
	vcodec_fakefw_stats stats;
	uint32_t irq;
	uint32_t header_id;
	uint32_t cmd[VCODEC_PKT_MAX/4];
	uint32_t out[VCODEC_PKT_MAX/4];
	uint32_t dbg[VCODEC_PKT_MAX/4];
	fake_dec dec;
	vcodec_map_ops map_ops;
	spinlock map_lock;
	fake_mapping maps[FAKE_MAPS];
	uint64_t next_iova;
};

static vcodec_fakefw*fw_of(vcodec_core*core){
	return core?core->vpu_data:NULL;
}

static void raise_irq(vcodec_fakefw*fw,uint32_t status){
	__atomic_or_fetch(&fw->irq,status,__ATOMIC_ACQ_REL);
	fw->stats.irqs++;
	vcodec_hfi_irq(fw->core);
}

static int put(vcodec_fakefw*fw,unsigned queue,const void*msg,size_t bytes){
	bool bell;
	int r;
	spinlock_lock(&fw->lock);
	r=vcodec_queue_write(&fw->core->queues[queue],fw->core->hfi.layout,msg,bytes,&bell);
	spinlock_unlock(&fw->lock);
	return r;
}

/* Whether the VPU could still reach addr: a buffer handed back after its unmap is a DMA into nothing. */
static void check_mapped(vcodec_fakefw*fw,uint64_t addr){
	bool live=false;
	if(!addr)return;
	spinlock_lock(&fw->map_lock);
	for(unsigned i=0;i<FAKE_MAPS;i++)
		if(fw->maps[i].live&&addr>=fw->maps[i].iova&&addr<fw->maps[i].iova+fw->maps[i].span)live=true;
	spinlock_unlock(&fw->map_lock);
	if(!live)fw->stats.dma_after_unmap++;
}

static fake_session*fake_find(vcodec_fakefw*fw,uint32_t id){
	fake_session*free_slot=NULL;
	for(unsigned i=0;i<FAKE_SESSIONS;i++){
		if(fw->dec.s[i].used&&fw->dec.s[i].id==id)return &fw->dec.s[i];
		if(!fw->dec.s[i].used&&!free_slot)free_slot=&fw->dec.s[i];
	}
	if(free_slot){
		*free_slot=(fake_session){.id=id,.used=true};
	}
	return free_slot;
}

static void push_buf(fake_buf*list,unsigned*n,const fake_buf*b){
	if(*n<FAKE_BUFS)list[(*n)++]=*b;
}

static bool pop_buf(fake_buf*list,unsigned*n,fake_buf*b){
	if(!*n)return false;
	*b=list[0];
	memmove(list,list+1,(*n-1U)*sizeof(*list));
	(*n)--;
	return true;
}

/* A long-term reference marked or used: inside the count the session set, a use naming one at least. */
static void ltr(vcodec_fakefw*fw,fake_session*s,bool mark,uint32_t v){
	if(mark?v>=s->ltr_count:!v||v>=1U<<s->ltr_count)fw->stats.bad_ltr++;
	else if(mark)fw->stats.ltr_marks++;
	else fw->stats.ltr_uses++;
}

/* gen2 messages */

static void put2(vcodec_fakefw*fw,uint32_t*irq){
	if(!put(fw,VCODEC_QUEUE_MSG,fw->out,((hfi2_header*)fw->out)->size)){
		fw->stats.replies++;
		*irq|=VCODEC_IRQ_MSG;
	}
}

static void buffer2(vcodec_fakefw*fw,fake_session*s,uint32_t type,uint32_t port,const fake_buf*b,uint32_t data,
	uint32_t flags,uint32_t picture,uint32_t*irq){
	hfi2_buffer hb={.type=type,.index=b->index,.base_address=b->addr,.buffer_size=b->size,.data_size=data,
		.timestamp=b->ts,.flags=flags};
	check_mapped(fw,b->addr);
	hfi2_begin(fw->out,sizeof(fw->out),s->id,++fw->header_id);
	if(fw->dec.info_next)hfi2_append(fw->out,sizeof(fw->out),&(hfi2_packet){.type=fw->dec.info_next,
		.flags=HFI2_FW_INFORMATION},NULL,0);
	fw->dec.info_next=0;
	if(picture)hfi2_append(fw->out,sizeof(fw->out),&(hfi2_packet){.type=HFI2_PROP_PICTURE_TYPE,
		.payload_info=HFI2_PAYLOAD_U32,.port=HFI2_PORT_RAW},&picture,4);
	hfi2_append(fw->out,sizeof(fw->out),&(hfi2_packet){.type=HFI2_CMD_BUFFER,.port=port,
		.payload_info=HFI2_PAYLOAD_STRUCTURE,.flags=HFI2_FW_SUCCESS},&hb,sizeof(hb));
	put2(fw,irq);
}

static void settings2(vcodec_fakefw*fw,fake_session*s,uint32_t*irq){
	const uint32_t res=fw->dec.width<<16|fw->dec.height,min=4,depth=8U<<16|8U;
	hfi2_begin(fw->out,sizeof(fw->out),s->id,++fw->header_id);
	hfi2_append(fw->out,sizeof(fw->out),&(hfi2_packet){.type=HFI2_PROP_BITSTREAM_RESOLUTION,
		.payload_info=HFI2_PAYLOAD_U32,.port=HFI2_PORT_BITSTREAM},&res,4);
	hfi2_append(fw->out,sizeof(fw->out),&(hfi2_packet){.type=HFI2_PROP_BUFFER_FW_MIN_OUTPUT_COUNT,
		.payload_info=HFI2_PAYLOAD_U32,.port=HFI2_PORT_BITSTREAM},&min,4);
	hfi2_append(fw->out,sizeof(fw->out),&(hfi2_packet){.type=HFI2_PROP_LUMA_CHROMA_BIT_DEPTH,
		.payload_info=HFI2_PAYLOAD_U32,.port=HFI2_PORT_BITSTREAM},&depth,4);
	hfi2_append(fw->out,sizeof(fw->out),&(hfi2_packet){.type=HFI2_CMD_SETTINGS_CHANGE,
		.port=HFI2_PORT_BITSTREAM,.flags=HFI2_FW_SUCCESS},NULL,0);
	put2(fw,irq);
	s->announced=true;
	s->width=fw->dec.width;
	s->height=fw->dec.height;
}

static void info2(vcodec_fakefw*fw,fake_session*s,uint32_t type,uint32_t*irq){
	hfi2_begin(fw->out,sizeof(fw->out),s->id,++fw->header_id);
	hfi2_append(fw->out,sizeof(fw->out),&(hfi2_packet){.type=type,.flags=HFI2_FW_INFORMATION},NULL,0);
	put2(fw,irq);
}

/* gen1 messages */

static void put1(vcodec_fakefw*fw,uint32_t*irq){
	if(!put(fw,VCODEC_QUEUE_MSG,fw->out,fw->out[0])){
		fw->stats.replies++;
		*irq|=VCODEC_IRQ_MSG;
	}
}

static void ebd1(vcodec_fakefw*fw,fake_session*s,const fake_buf*b,uint32_t*irq){
	uint32_t*o=fw->out;
	if(b->addr!=0xdeadb000U)check_mapped(fw,b->addr);
	memset(o,0,36);
	o[0]=36;o[1]=HFI1_MSG_SESSION_EMPTY_BUFFER;o[2]=s->id;o[5]=b->size;o[6]=b->index;o[7]=(uint32_t)b->addr;
	put1(fw,irq);
}

static void fbd1(vcodec_fakefw*fw,fake_session*s,bool output2,const fake_buf*b,uint32_t data,uint32_t flags,
	uint32_t picture,uint32_t*irq){
	uint32_t*o=fw->out;
	check_mapped(fw,b->addr);
	memset(o,0,100);
	o[0]=100;o[1]=HFI1_MSG_SESSION_FILL_BUFFER;o[2]=s->id;o[3]=output2;
	o[6]=(uint32_t)(b->ts>>32);o[7]=(uint32_t)b->ts;o[8]=flags;o[12]=b->size;o[13]=data;
	o[21]=b->index;o[22]=picture;o[23]=(uint32_t)b->addr;
	put1(fw,irq);
}

/* The encoder's compressed form: 18 words. */
static void fbd1c(vcodec_fakefw*fw,fake_session*s,const fake_buf*b,uint32_t data,uint32_t flags,uint32_t picture,
	uint32_t error,uint32_t*irq){
	uint32_t*o=fw->out;
	check_mapped(fw,b->addr);
	memset(o,0,72);
	o[0]=72;o[1]=HFI1_MSG_SESSION_FILL_BUFFER;o[2]=s->id;
	o[3]=(uint32_t)(b->ts>>32);o[4]=(uint32_t)b->ts;o[5]=error;o[6]=flags;o[11]=b->size;o[12]=data;
	o[14]=b->index;o[15]=picture;o[16]=(uint32_t)b->addr;
	put1(fw,irq);
}

/* An output buffer back: a decoded frame, or a coded one. */
static void out_buf(vcodec_fakefw*fw,fake_session*s,const fake_buf*b,uint32_t data,bool last,uint32_t picture,
	uint32_t*irq){
	bool overflow=s->enc&&data&&fw->dec.enc_overflow;
	if(overflow)fw->dec.enc_overflow=false;
	if(overflow&&!fw->gen1)fw->dec.info_next=HFI2_INFO_BUFFER_OVERFLOW;
	if(fw->gen1){
		if(s->enc)fbd1c(fw,s,b,data,last?HFI1_BUFFERFLAG_EOS:0,picture,overflow?HFI1_ERR_SESSION_ENC_OVERFLOW:0,irq);
		else fbd1(fw,s,true,b,data,last?HFI1_BUFFERFLAG_EOS:0,picture,irq);
	}else if(s->enc){
		buffer2(fw,s,HFI2_BUFFER_BITSTREAM,HFI2_PORT_BITSTREAM,b,data,last?HFI2_BUF_FW_LAST:0,picture,irq);
	}else{
		buffer2(fw,s,HFI2_BUFFER_RAW,HFI2_PORT_RAW,b,data,last?HFI2_BUF_FW_LAST:0,picture,irq);
	}
}

/* An input buffer back: a bitstream consumed, or a raw frame. */
static void in_buf(vcodec_fakefw*fw,fake_session*s,const fake_buf*b,uint32_t*irq){
	if(fw->gen1)ebd1(fw,s,b,irq);
	else if(s->enc)buffer2(fw,s,HFI2_BUFFER_RAW,HFI2_PORT_RAW,b,0,0,0,irq);
	else buffer2(fw,s,HFI2_BUFFER_BITSTREAM,HFI2_PORT_BITSTREAM,b,0,0,0,irq);
}

static void seq1(vcodec_fakefw*fw,fake_session*s,uint32_t*irq){
	uint32_t*o=fw->out;
	const uint32_t body[]={
		HFI1_EVENT_SEQUENCE_CHANGED,HFI1_EVENT_DATA_SEQUENCE_CHANGED_INSUFFICIENT,2,
		HFI1_PROPERTY_PARAM_FRAME_SIZE,HFI1_BUFFER_OUTPUT2,fw->dec.width,fw->dec.height,
		HFI1_PROPERTY_PARAM_VDEC_DPB_COUNTS,4,4,4,4,4,
	};
	fake_buf b;
	o[0]=(uint32_t)(12+sizeof(body));o[1]=HFI1_MSG_EVENT_NOTIFY;o[2]=s->id;
	memcpy(o+3,body,sizeof(body));
	put1(fw,irq);
	/* Insufficient: the DPB of the old size comes back for the host to reallocate. */
	while(pop_buf(s->dpb,&s->ndpb,&b))fbd1(fw,s,false,&b,0,0,0,irq);
	s->announced=true;
	s->waiting=true;
	s->width=fw->dec.width;
	s->height=fw->dec.height;
}

/* Frames out while both a decoded picture and an output buffer wait; then the drain's end. */
static void emit_frames(vcodec_fakefw*fw,fake_session*s,uint32_t*irq){
	fake_buf b;
	while(s->ndecoded&&s->nout&&!fw->dec.hold&&!s->out_paused){
		bool key=!s->first_frame_sent||s->force_key;
		uint32_t picture=fw->gen1?key?HFI1_PICTURE_IDR:HFI1_PICTURE_P:key?HFI2_PICTURE_IDR:HFI2_PICTURE_P;
		pop_buf(s->out,&s->nout,&b);
		b.ts=s->decoded[0];
		memmove(s->decoded,s->decoded+1,(s->ndecoded-1U)*sizeof(*s->decoded));
		s->ndecoded--;
		out_buf(fw,s,&b,s->enc?fw->dec.enc_bytes:fw->dec.frame_bytes,false,picture,irq);
		s->first_frame_sent=true;
		s->force_key=false;
		fw->stats.frames++;
	}
	if(!s->drain||s->ndecoded||s->nin||fw->dec.hold)return;
	if(s->nout){
		pop_buf(s->out,&s->nout,&b);
		out_buf(fw,s,&b,0,true,0,irq);
	}else if(!fw->gen1&&!s->enc){
		info2(fw,s,HFI2_INFO_DRAIN_LAST,irq);
	}else return;
	s->drain=false;
	/* Gen2: DRAIN_LAST pauses the output port (Linux iris sets OUTPUT_PAUSE). */
	if(!fw->gen1)s->out_paused=true;
}

static void decode_one(vcodec_fakefw*fw,fake_session*s,const fake_buf*b,uint32_t*irq){
	in_buf(fw,s,b,irq);
	if(s->ndecoded<FAKE_BUFS)s->decoded[s->ndecoded++]=b->ts;
}

static void run_pending(vcodec_fakefw*fw,fake_session*s,uint32_t*irq){
	fake_buf b;
	while(!fw->dec.hold&&!s->waiting&&s->output_running&&pop_buf(s->in,&s->nin,&b))decode_one(fw,s,&b,irq);
	emit_frames(fw,s,irq);
}

/* Everything of a port back, empty: a stop, flush or close. */
static void return_all(vcodec_fakefw*fw,fake_session*s,bool input,bool output,uint32_t*irq){
	fake_buf b;
	while(input&&pop_buf(s->in,&s->nin,&b))in_buf(fw,s,&b,irq);
	while(output&&pop_buf(s->out,&s->nout,&b))out_buf(fw,s,&b,0,false,0,irq);
	while(output&&fw->gen1&&pop_buf(s->dpb,&s->ndpb,&b))fbd1(fw,s,false,&b,0,0,0,irq);
	if(output)s->ndecoded=0;
	/* A drain the stop cut short is over: nothing is left to end it. */
	s->drain=false;
}

/* Gen2: one command packet. true when it is fully handled (no default answer). */
static bool dec2(vcodec_fakefw*fw,uint32_t session_id,const hfi2_packet*pkt,vcodec_fakefw_action action,uint32_t*irq){
	fake_session*s;
	size_t n;
	const void*payload=hfi2_payload(pkt,&n);
	if(!fw->dec.on||!session_id||!(s=fake_find(fw,session_id)))return false;
	switch(pkt->type){
		case HFI2_PROP_CODEC:
			if(payload&&n>=4)s->enc=*(const uint32_t*)payload==HFI2_CODEC_ENCODE_AVC||
				*(const uint32_t*)payload==HFI2_CODEC_ENCODE_HEVC;
			return false;
		case HFI2_PROP_REQUEST_SYNC_FRAME:
			s->force_key=true;
			return false;
		case HFI2_PROP_LTR_COUNT:
			if(payload&&n>=4)s->ltr_count=*(const uint32_t*)payload;
			return false;
		case HFI2_PROP_LTR_MARK:case HFI2_PROP_LTR_USE:
			if(payload&&n>=4)ltr(fw,s,pkt->type==HFI2_PROP_LTR_MARK,*(const uint32_t*)payload);
			return false;
		case HFI2_CMD_BUFFER:{
			hfi2_buffer hb;
			fake_buf b;
			if(!payload||n<sizeof(hb))return false;
			memcpy(&hb,payload,sizeof(hb));
			b=(fake_buf){.index=hb.index,.size=hb.data_size,.addr=hb.base_address,.ts=hb.timestamp};
			if(hb.flags&HFI2_BUF_HOST_RELEASE){
				if(hb.type!=HFI2_BUFFER_DPB)__atomic_add_fetch(&fw->stats.internal_releases,1,__ATOMIC_RELAXED);
				fake_buf in;
				if(fw->dec.lose_release&&hb.type!=HFI2_BUFFER_DPB&&pop_buf(s->in,&s->nin,&in)){
					fw->dec.lose_release=false;
					fw->dec.unreleased=hb.base_address;
					in_buf(fw,s,&in,irq);
					return true;
				}
				return false;
			}
			/* Input while the pipeline drains: what a host must hold back. */
			if(s->drain&&hb.type==(s->enc?HFI2_BUFFER_RAW:HFI2_BUFFER_BITSTREAM))fw->stats.input_mid_drain++;
			if(s->enc){
				/* Raw frames in, bitstream slots out; nothing to announce. */
				if(hb.type==HFI2_BUFFER_BITSTREAM)push_buf(s->out,&s->nout,&b);
				else if(hb.type==HFI2_BUFFER_RAW)push_buf(s->in,&s->nin,&b);
				else return false;
				run_pending(fw,s,irq);
				return true;
			}
			if(hb.type==HFI2_BUFFER_RAW){
				push_buf(s->out,&s->nout,&b);
				emit_frames(fw,s,irq);
				return true;
			}
			if(hb.type!=HFI2_BUFFER_BITSTREAM)return false;
			if(fw->dec.hold){
				push_buf(s->in,&s->nin,&b);
				return true;
			}
			if(!s->announced||s->width!=fw->dec.width||s->height!=fw->dec.height){
				if(s->announced&&s->output_running){
					/* A change mid-stream: the output comes back, the last one marked, and waits. */
					fake_buf o;
					while(pop_buf(s->out,&s->nout,&o))
						buffer2(fw,s,HFI2_BUFFER_RAW,HFI2_PORT_RAW,&o,0,HFI2_BUF_FW_PSC_LAST,0,irq);
					s->output_running=false;
				}
				settings2(fw,s,irq);
			}
			push_buf(s->in,&s->nin,&b);
			run_pending(fw,s,irq);
			return true;
		}
		case HFI2_CMD_RESUME:
			if(payload&&n>=4&&*(const uint32_t*)payload==HFI2_CMD_DRAIN){
				/* Only the port the drain paused resumes from it. */
				if(pkt->port==(s->enc?HFI2_PORT_BITSTREAM:HFI2_PORT_RAW)&&s->out_paused)s->out_paused=false;
				else fw->stats.bad_resume++;
				run_pending(fw,s,irq);
				return false;
			}
			/* fall through */
		case HFI2_CMD_START:
			if(pkt->port==(s->enc?HFI2_PORT_BITSTREAM:HFI2_PORT_RAW))s->output_running=true;
			run_pending(fw,s,irq);
			return false;
		case HFI2_CMD_DRAIN:
			s->drain=true;
			emit_frames(fw,s,irq);
			return false;
		case HFI2_CMD_STOP:
			if(action!=VCODEC_FAKEFW_DROP)
				return_all(fw,s,pkt->port==(s->enc?HFI2_PORT_RAW:HFI2_PORT_BITSTREAM),
					pkt->port==(s->enc?HFI2_PORT_BITSTREAM:HFI2_PORT_RAW),irq);
			if(pkt->port==(s->enc?HFI2_PORT_BITSTREAM:HFI2_PORT_RAW))s->output_running=s->out_paused=false;
			return false;
		case HFI2_CMD_CLOSE:
			if(action!=VCODEC_FAKEFW_DROP){
				return_all(fw,s,true,true,irq);
				s->used=false;
			}
			return false;
		default:
			return false;
	}
}

/* Gen1: one command. true when it is fully handled. */
static bool dec1(vcodec_fakefw*fw,uint32_t session_id,const uint32_t*w,size_t bytes,vcodec_fakefw_action action,
	uint32_t*irq){
	fake_session*s;
	fake_buf b;
	if(!fw->dec.on||!session_id||!(s=fake_find(fw,session_id)))return false;
	switch(w[1]){
		case HFI1_CMD_SYS_SESSION_INIT:
			s->enc=bytes>=16&&w[3]==HFI1_DOMAIN_ENCODER;
			return false;
		case HFI1_CMD_SESSION_SET_PROPERTY:
			if(bytes>=20&&w[4]==HFI1_PROPERTY_CONFIG_VENC_REQUEST_SYNC_FRAME)s->force_key=true;
			/* LTRMODE: mode, count, trust mode; MARKLTRFRAME: the index; USELTRFRAME: the mask first. */
			if(bytes>=32&&w[4]==HFI1_PROPERTY_PARAM_VENC_LTRMODE)s->ltr_count=w[6];
			if(bytes>=24&&(w[4]==HFI1_PROPERTY_CONFIG_VENC_MARKLTRFRAME||w[4]==HFI1_PROPERTY_CONFIG_VENC_USELTRFRAME))
				ltr(fw,s,w[4]==HFI1_PROPERTY_CONFIG_VENC_MARKLTRFRAME,w[5]);
			if(bytes>=32&&w[4]==HFI1_PROPERTY_PARAM_FRAME_SIZE&&w[5]==HFI1_BUFFER_OUTPUT2){
				s->host_width=w[6];
				s->host_height=w[7];
			}
			return false;
		case HFI1_CMD_SESSION_START:
			s->output_running=true;
			return false;
		case HFI1_CMD_SESSION_EMPTY_BUFFER:
			if(s->enc){
				/* The uncompressed plane 0 form: a view id first, the tag and address later. */
				b=(fake_buf){.index=w[12],.size=w[10],.addr=w[13],.ts=(uint64_t)w[4]<<32|w[5]};
				if(w[6]&HFI1_BUFFERFLAG_EOS){
					ebd1(fw,s,&b,irq);
					s->drain=true;
					emit_frames(fw,s,irq);
					return true;
				}
				push_buf(s->in,&s->nin,&b);
				run_pending(fw,s,irq);
				return true;
			}
			b=(fake_buf){.index=w[11],.size=w[10],.addr=w[12],.ts=(uint64_t)w[3]<<32|w[4]};
			if(fw->dec.hold){
				push_buf(s->in,&s->nin,&b);
				return true;
			}
			if(w[5]&HFI1_BUFFERFLAG_EOS){
				ebd1(fw,s,&b,irq);
				s->drain=true;
				emit_frames(fw,s,irq);
				return true;
			}
			if(!s->announced&&(s->host_width!=fw->dec.width||s->host_height!=fw->dec.height))seq1(fw,s,irq);
			else if(s->announced&&(s->width!=fw->dec.width||s->height!=fw->dec.height)){
				fake_buf o;
				while(pop_buf(s->out,&s->nout,&o))fbd1(fw,s,true,&o,0,0,0,irq);
				seq1(fw,s,irq);
			}else if(!s->announced){
				s->announced=true;
				s->width=fw->dec.width;
				s->height=fw->dec.height;
			}
			push_buf(s->in,&s->nin,&b);
			run_pending(fw,s,irq);
			return true;
		case HFI1_CMD_SESSION_FILL_BUFFER:
			b=(fake_buf){.index=w[7],.size=w[5],.addr=w[8]};
			if(w[3]||s->enc)push_buf(s->out,&s->nout,&b);
			else push_buf(s->dpb,&s->ndpb,&b);
			emit_frames(fw,s,irq);
			return true;
		case HFI1_CMD_SESSION_CONTINUE:
			s->waiting=false;
			run_pending(fw,s,irq);
			return true;
		case HFI1_CMD_SESSION_FLUSH:
			if(action!=VCODEC_FAKEFW_DROP)return_all(fw,s,true,true,irq);
			return false;
		case HFI1_CMD_SESSION_STOP:
			if(action!=VCODEC_FAKEFW_DROP)return_all(fw,s,true,true,irq);
			s->output_running=false;
			return false;
		case HFI1_CMD_SYS_SESSION_END:
			if(action!=VCODEC_FAKEFW_DROP)s->used=false;
			return false;
		default:
			return false;
	}
}

static int rule_for(vcodec_fakefw*fw,uint32_t type,vcodec_fakefw_action*action){
	for(unsigned i=0;i<RULES;i++)if(fw->rules[i].times&&fw->rules[i].type==type){
		fw->rules[i].times--;
		*action=fw->rules[i].action;
		return 0;
	}
	return ENOENT;
}

static void record(vcodec_fakefw*fw,uint32_t session_id,const hfi2_packet*pkt){
	vcodec_fakefw_cmd*c=&fw->log[fw->count%VCODEC_FAKEFW_LOG];
	size_t bytes;
	const uint32_t*arg=hfi2_payload(pkt,&bytes);
	*c=(vcodec_fakefw_cmd){
		.session_id=session_id,.type=pkt->type,.flags=pkt->flags,.port=pkt->port,
		.payload_info=pkt->payload_info,.packet_id=pkt->packet_id,
	};
	if(arg&&bytes>=4)c->arg[0]=arg[0];
	if(arg&&bytes>=8)c->arg[1]=arg[1];
	fw->count++;
	fw->stats.commands++;
}

static int reply(vcodec_fakefw*fw,uint32_t session_id,const hfi2_packet*cmd,vcodec_fakefw_action action){
	static const char version[]=VCODEC_FAKEFW_VERSION;
	uint8_t text[128]={0};
	hfi2_buffer hb;
	hfi2_packet pkt={.type=cmd->type,.port=cmd->port,.packet_id=cmd->packet_id,.flags=HFI2_FW_SUCCESS};
	const void*payload=NULL;
	size_t bytes=0;
	int r;
	switch(action){
		case VCODEC_FAKEFW_REFUSE:
			pkt.flags=session_id?HFI2_FW_SESSION_ERROR:0;
			break;
		case VCODEC_FAKEFW_SYS_ERROR:
			session_id=0;
			pkt=(hfi2_packet){.type=HFI2_SYS_ERROR_WD_TIMEOUT,.flags=HFI2_FW_SYSTEM_ERROR};
			break;
		default:
			if(cmd->type==HFI2_PROP_IMAGE_VERSION){
				/* Firmware pads the version to 128 bytes with NULs. */
				memcpy(text,version,sizeof(version));
				payload=text;
				bytes=sizeof(text);
				pkt.payload_info=HFI2_PAYLOAD_STRING;
			}
			break;
	}
	if(action!=VCODEC_FAKEFW_SYS_ERROR&&cmd->type==HFI2_CMD_BUFFER){
		/* A buffer answer always carries the buffer: here a release, done. */
		const void*p=hfi2_payload(cmd,&bytes);
		if(!p||bytes<sizeof(hb))return EPROTO;
		memcpy(&hb,p,sizeof(hb));
		hb.flags=HFI2_BUF_FW_RELEASE_DONE;
		payload=&hb;
		bytes=sizeof(hb);
		pkt.payload_info=HFI2_PAYLOAD_STRUCTURE;
	}
	if((r=hfi2_begin(fw->out,sizeof(fw->out),session_id,++fw->header_id))||
	   (r=hfi2_append(fw->out,sizeof(fw->out),&pkt,payload,bytes)))return r;
	if(action==VCODEC_FAKEFW_CORRUPT)((hfi2_header*)fw->out)->num_packets++;
	if((r=put(fw,VCODEC_QUEUE_MSG,fw->out,((hfi2_header*)fw->out)->size)))return r;
	fw->stats.replies++;
	return 0;
}

/* Gen2: take every command message, answer what the script or the flags ask for. */
static void run2(vcodec_fakefw*fw,uint32_t*irq_out){
	vcodec_queue*q=&fw->core->queues[VCODEC_QUEUE_CMD];
	uint32_t irq=0;
	size_t bytes;
	while(!vcodec_queue_read(q,fw->cmd,sizeof(fw->cmd),&bytes)){
		const hfi2_header*hdr=(const hfi2_header*)fw->cmd;
		const hfi2_packet*pkt;
		size_t at=sizeof(*hdr);
		bool bad=hfi2_check_msg(fw->cmd,bytes)!=0;
		for(;!bad&&(pkt=hfi2_packet_at(fw->cmd,bytes,&at));)bad=hfi2_check_packet(pkt)!=0;
		if(bad){
			fw->stats.bad_commands++;
			continue;
		}
		at=sizeof(*hdr);
		while((pkt=hfi2_packet_at(fw->cmd,bytes,&at))){
			vcodec_fakefw_action action=VCODEC_FAKEFW_REPLY;
			uint32_t session_id=hdr->session_id;
			bool scripted=!rule_for(fw,pkt->type,&action);
			size_t n;
			const uint32_t*arg=hfi2_payload(pkt,&n);
			if(pkt->type==HFI2_CMD_OPEN&&arg&&n>=4)session_id=arg[0];
			record(fw,session_id,pkt);
			if(dec2(fw,session_id,pkt,action,&irq))continue;
			if(!scripted&&!(pkt->flags&HFI2_HOST_RESPONSE_REQUIRED))continue;
			if(action==VCODEC_FAKEFW_DROP)continue;
			if(action==VCODEC_FAKEFW_WATCHDOG){
				irq|=VCODEC_IRQ_WATCHDOG;
				continue;
			}
			if(!reply(fw,session_id,pkt,action))irq|=VCODEC_IRQ_MSG;
		}
	}
	*irq_out|=irq;
}

/* Gen1: one packet per message, answers by hfi1_answer(), errors in the answer's error word. */

static void record1(vcodec_fakefw*fw,const uint32_t*w,size_t bytes,uint32_t session_id,bool session){
	vcodec_fakefw_cmd*c=&fw->log[fw->count%VCODEC_FAKEFW_LOG];
	size_t at=session?3:2;
	*c=(vcodec_fakefw_cmd){.session_id=session_id,.type=w[1]};
	/* Properties: skip num_properties, so arg[0] is the property id. */
	if(w[1]==HFI1_CMD_SYS_SET_PROPERTY||w[1]==HFI1_CMD_SESSION_SET_PROPERTY||
	   w[1]==HFI1_CMD_SYS_GET_PROPERTY||w[1]==HFI1_CMD_SESSION_GET_PROPERTY)at++;
	if(bytes/4>at)c->arg[0]=w[at];
	if(bytes/4>at+1)c->arg[1]=w[at+1];
	fw->count++;
	fw->stats.commands++;
}

static int reply1(vcodec_fakefw*fw,const uint32_t*cmd,uint32_t session_id,vcodec_fakefw_action action){
	uint32_t*o=fw->out;
	uint32_t type=hfi1_answer(cmd[1]);
	size_t n;
	bool session=hfi1_msg_has_session(type);
	uint32_t error=action==VCODEC_FAKEFW_REFUSE?(session?HFI1_ERR_SESSION_FATAL:HFI1_ERR_SYS_FATAL):HFI1_ERR_NONE;
	int r;
	memset(fw->out,0,256);
	if(action==VCODEC_FAKEFW_SYS_ERROR){
		o[0]=sizeof(hfi1_event);
		o[1]=HFI1_MSG_EVENT_NOTIFY;
		o[3]=HFI1_EVENT_SYS_ERROR;
		n=6;
	}else if(type==HFI1_MSG_SYS_INIT){
		/* error, two properties: the codecs and the session limit */
		const uint32_t body[]={error,2,HFI1_PROPERTY_PARAM_CODEC_SUPPORTED,
			HFI1_CODEC_H264|HFI1_CODEC_HEVC|HFI1_CODEC_VP9|HFI1_CODEC_VP8,HFI1_CODEC_H264|HFI1_CODEC_HEVC,
			HFI1_PROPERTY_PARAM_MAX_SESSIONS_SUPPORTED,16};
		memcpy(o+2,body,sizeof(body));
		n=2+ARRAY_SIZE(body);
	}else if(type==HFI1_MSG_SYS_PROPERTY_INFO){
		static const char version[]=VCODEC_FAKEFW_VERSION;
		o[2]=action==VCODEC_FAKEFW_REFUSE?0:1;
		o[3]=cmd[3];
		memcpy(o+4,version,sizeof(version));
		/* Firmware pads the version to 128 bytes. */
		n=4+128/4;
	}else if(type==HFI1_MSG_SESSION_PROPERTY_INFO){
		/* BUFFER_REQUIREMENTS: the DPB on OUTPUT, frames on OUTPUT2, two internal buffers. */
		/* Frames a page larger than the host's formula, so a slot of only that size is short (review M7). */
		fake_session*fs=fw->dec.on?fake_find(fw,session_id):NULL;
		const uint32_t frames=fs&&fs->host_width?vcodec_gen1_frame_size(VCODEC_COLOR_NV12,fs->host_width,fs->host_height)+4096U:0;
		const uint32_t scratch=fw->dec.scratch_size?:0x20000,scratches=fw->dec.scratch_count?:1U;
		const uint32_t req[][8]={
			{HFI1_BUFFER_OUTPUT,0,0,4,0,4,1,4096},
			{HFI1_BUFFER_OUTPUT2,frames,0,5,0,5,1,4096},
			{HFI1_BUFFER_INTERNAL_SCRATCH,scratch,0,scratches,0,scratches,1,4096},
			{HFI1_BUFFER_INTERNAL_PERSIST_1,0x10000,0,1,0,1,1,4096},
		};
		/* An encoder: raw frames on INPUT, bitstream slots on OUTPUT as large as asked. */
		const uint32_t enc_req[][8]={
			{HFI1_BUFFER_INPUT,0,0,4,0,4,1,4096},
			{HFI1_BUFFER_OUTPUT,fw->dec.enc_out_req,0,4,0,4,1,4096},
			{HFI1_BUFFER_INTERNAL_SCRATCH,0x20000,0,1,0,1,1,4096},
			{HFI1_BUFFER_INTERNAL_PERSIST_1,0x10000,0,1,0,1,1,4096},
		};
		o[2]=session_id;
		o[3]=1;
		o[4]=cmd[4];
		if(fs&&fs->enc)memcpy(o+5,enc_req,sizeof(enc_req));
		else memcpy(o+5,req,sizeof(req));
		n=5+sizeof(req)/4;
	}else if(session){
		o[2]=session_id;
		o[3]=error;
		n=4;
		if(type==HFI1_MSG_SYS_SESSION_INIT||type==HFI1_MSG_SESSION_FLUSH||type==HFI1_MSG_SESSION_RELEASE_BUFFERS)n=5;
		if(type==HFI1_MSG_SESSION_RELEASE_BUFFERS&&cmd[3]!=HFI1_BUFFER_OUTPUT)
			__atomic_add_fetch(&fw->stats.internal_releases,1,__ATOMIC_RELAXED);
		if(type==HFI1_MSG_SESSION_EMPTY_BUFFER){
			/* offset, filled length, tag, address, extradata: the buffer comes back */
			o[4]=cmd[8];
			o[5]=cmd[10];
			o[6]=cmd[11];
			o[7]=cmd[12];
			n=9;
		}
	}else{
		o[2]=error;
		n=3;
	}
	if(action!=VCODEC_FAKEFW_SYS_ERROR)o[1]=type;
	o[0]=(uint32_t)(n*4);
	/* Cut short below its type's fixed part. */
	if(action==VCODEC_FAKEFW_CORRUPT)o[0]=12;
	if((r=put(fw,VCODEC_QUEUE_MSG,fw->out,o[0])))return r;
	fw->stats.replies++;
	return 0;
}

static void run1(vcodec_fakefw*fw,uint32_t*irq){
	vcodec_queue*q=&fw->core->queues[VCODEC_QUEUE_CMD];
	size_t bytes;
	while(!vcodec_queue_read(q,fw->cmd,sizeof(fw->cmd),&bytes)){
		const uint32_t*w=fw->cmd;
		vcodec_fakefw_action action=VCODEC_FAKEFW_REPLY;
		uint32_t session_id;
		bool session,scripted;
		if(hfi1_check_cmd(w,bytes)){
			fw->stats.bad_commands++;
			continue;
		}
		session=bytes>=12&&w[1]!=HFI1_CMD_SYS_INIT&&w[1]!=HFI1_CMD_SYS_PC_PREP&&w[1]!=HFI1_CMD_SYS_SET_PROPERTY&&
			w[1]!=HFI1_CMD_SYS_GET_PROPERTY&&w[1]!=HFI1_CMD_SYS_SET_RESOURCE&&w[1]!=HFI1_CMD_SYS_RELEASE_RESOURCE&&
			w[1]!=HFI1_CMD_SYS_PING;
		session_id=session?w[2]:0;
		scripted=!rule_for(fw,w[1],&action);
		record1(fw,w,bytes,session_id,session);
		if(dec1(fw,session_id,w,bytes,action,irq))continue;
		/* Venus 3xx/4xx never answer SYS_PC_PREP (Linux venus_suspend_3xx does not wait for it). */
		if(!scripted&&(!hfi1_answer(w[1])||w[1]==HFI1_CMD_SYS_PC_PREP))continue;
		if(action==VCODEC_FAKEFW_DROP)continue;
		if(action==VCODEC_FAKEFW_WATCHDOG){
			*irq|=VCODEC_IRQ_WATCHDOG;
			continue;
		}
		if(!reply1(fw,w,session_id,action))*irq|=VCODEC_IRQ_MSG;
	}
}

static void run(vcodec_fakefw*fw){
	vcodec_queue*q=&fw->core->queues[VCODEC_QUEUE_CMD];
	uint32_t irq=0;
	fw->stats.doorbells++;
	if(__atomic_load_n(&q->hdr->read_idx,__ATOMIC_ACQUIRE)==__atomic_load_n(&q->hdr->write_idx,__ATOMIC_ACQUIRE))
		fw->stats.empty_doorbells++;
	if(fw->gen1)run1(fw,&irq);
	else run2(fw,&irq);
	if(irq)raise_irq(fw,irq);
}

static int fake_map_add(vcodec_fakefw*fw,size_t span,unsigned prot,uint64_t*iova){
	int r=ENOSPC;
	spinlock_lock(&fw->map_lock);
	for(unsigned i=0;i<FAKE_MAPS;i++)if(!fw->maps[i].live){
		fw->maps[i]=(fake_mapping){.iova=fw->next_iova,.span=span,.prot=prot,.live=true};
		*iova=fw->next_iova;
		fw->next_iova+=round_up(span,0x10000U);
		r=0;
		break;
	}
	spinlock_unlock(&fw->map_lock);
	return r;
}

static bool fake_map_drop(vcodec_fakefw*fw,uint64_t iova,size_t span){
	bool found=false;
	spinlock_lock(&fw->map_lock);
	for(unsigned i=0;i<FAKE_MAPS;i++)if(fw->maps[i].live&&fw->maps[i].iova==iova&&fw->maps[i].span==span){
		fw->maps[i].live=false;
		found=true;
		break;
	}
	spinlock_unlock(&fw->map_lock);
	return found;
}

static int fake_map_fn(void*context,const struct dma_sg*sg,unsigned count,size_t span,unsigned prot,uint64_t*iova){
	vcodec_fakefw*fw=context;
	int r;
	(void)sg;
	if(!count||!span)return EINVAL;
	if((r=fake_map_add(fw,span,prot,iova)))return r;
	__atomic_add_fetch(&fw->stats.maps,1,__ATOMIC_RELAXED);
	if(prot==IOMMU_READ)__atomic_add_fetch(&fw->stats.maps_read_only,1,__ATOMIC_RELAXED);
	if(!(prot&IOMMU_READ)&&(prot&IOMMU_WRITE))__atomic_add_fetch(&fw->stats.maps_write_only,1,__ATOMIC_RELAXED);
	return 0;
}

static void fake_unmap(void*context,uint64_t iova,size_t span){
	vcodec_fakefw*fw=context;
	if(fake_map_drop(fw,iova,span))__atomic_add_fetch(&fw->stats.unmaps,1,__ATOMIC_RELAXED);
	else __atomic_add_fetch(&fw->stats.bad_unmaps,1,__ATOMIC_RELAXED);
}

static int fake_alloc(void*context,size_t size,uint64_t*iova,void**handle){
	vcodec_fakefw*fw=context;
	int r=fake_map_add(fw,size,IOMMU_READ|IOMMU_WRITE,iova);
	if(!r){
		*handle=fw;
		__atomic_add_fetch(&fw->stats.allocs,1,__ATOMIC_RELAXED);
	}
	return r;
}

static void fake_free(void*context,void*handle,size_t size,uint64_t iova){
	vcodec_fakefw*fw=context;
	(void)handle;
	if(iova&&iova==fw->dec.unreleased)__atomic_add_fetch(&fw->stats.early_frees,1,__ATOMIC_RELAXED);
	if(fake_map_drop(fw,iova,size))__atomic_add_fetch(&fw->stats.frees,1,__ATOMIC_RELAXED);
	else __atomic_add_fetch(&fw->stats.bad_unmaps,1,__ATOMIC_RELAXED);
}

static int fake_power_on(vcodec_core*core){(void)core;return 0;}
static void fake_power_off(vcodec_core*core){(void)core;}
/* The queue headers ask for the doorbell from the start: a missed one shows as a command never taken. */
static int fake_boot(vcodec_core*core){(void)core;return 0;}
static void fake_doorbell(vcodec_core*core){
	vcodec_fakefw*fw=fw_of(core);
	if(fw)run(fw);
}
static uint32_t fake_irq_status(vcodec_core*core){
	vcodec_fakefw*fw=fw_of(core);
	return fw?__atomic_exchange_n(&fw->irq,0,__ATOMIC_ACQ_REL):0;
}
static int fake_prepare_collapse(vcodec_core*core){(void)core;return 0;}

static const vcodec_vpu_ops fake_vpu={
	.name="fakefw",
	.power_on=fake_power_on,
	.power_off=fake_power_off,
	.boot=fake_boot,
	.raise_doorbell=fake_doorbell,
	.irq_status=fake_irq_status,
	.prepare_collapse=fake_prepare_collapse,
};

#define FAKE_SFR_BYTES 4096U

vcodec_fakefw*vcodec_fakefw_create(vcodec_core*core){
	vcodec_fakefw*fw;
	bool gen1=core&&core->soc&&core->soc->hfi==VCODEC_HFI_GEN1;
	const vcodec_queue_layout*layout=gen1?&fake_layout1:&fake_layout2;
	size_t size=vcodec_queue_mem_size(layout);
	if(!core||!core->soc||core->queue_mem)return NULL;
	if(!(fw=calloc(1,sizeof(*fw))))return NULL;
	/* The queues, then an SFR as the real memory has one (design §8). */
	if(!(core->queue_mem=calloc(1,size+FAKE_SFR_BYTES))){
		free(fw);
		return NULL;
	}
	fw->core=core;
	fw->gen1=gen1;
	spinlock_init(&fw->lock);
	spinlock_init(&fw->map_lock);
	fw->next_iova=0x80000000U;
	fw->map_ops=(vcodec_map_ops){.context=fw,.map=fake_map_fn,.unmap=fake_unmap,.alloc=fake_alloc,.free=fake_free};
	vcodec_core_init(core);
	core->map=&fw->map_ops;
	core->queue_size=size;
	core->queue_iova=0x40000000U;
	core->sfr_mem=(uint8_t*)core->queue_mem+size;
	core->sfr_iova=core->queue_iova+size;
	vcodec_sfr_init(core->sfr_mem);
	core->hfi.layout=layout;
	core->vpu=&fake_vpu;
	core->vpu_data=fw;
	core->hfi_ops=gen1?&vcodec_hfi_gen1_ops:&vcodec_hfi_gen2_ops;
	return fw;
}

void vcodec_fakefw_destroy(vcodec_fakefw*fw){
	vcodec_core*core;
	if(!fw)return;
	core=fw->core;
	vcodec_hfi_deinit(core);
	free(core->queue_mem);
	core->queue_mem=core->sfr_mem=NULL;
	core->vpu=NULL;
	core->vpu_data=NULL;
	core->map=NULL;
	free(fw);
}

int vcodec_fakefw_expect(vcodec_fakefw*fw,uint32_t type,vcodec_fakefw_action action,unsigned times){
	if(!fw||!times)return EINVAL;
	for(unsigned i=0;i<RULES;i++)if(!fw->rules[i].times){
		fw->rules[i].type=type;
		fw->rules[i].action=action;
		fw->rules[i].times=times;
		return 0;
	}
	return ENOSPC;
}

int vcodec_fakefw_push(vcodec_fakefw*fw,const void*msg,size_t bytes,bool irq){
	int r;
	if(!fw||!msg)return EINVAL;
	if((r=put(fw,VCODEC_QUEUE_MSG,msg,bytes)))return r;
	if(irq)raise_irq(fw,VCODEC_IRQ_MSG);
	return 0;
}

int vcodec_fakefw_debug(vcodec_fakefw*fw,const char*text){
	hfi2_debug_header*hdr;
	size_t len,bytes;
	if(!fw||!text)return EINVAL;
	len=strlen(text);
	if(fw->gen1){
		hfi1_debug_hdr*h1=(hfi1_debug_hdr*)fw->dbg;
		bytes=round_up(sizeof(*h1)+len+1,4);
		if(bytes>VCODEC_PKT_MAX)return EMSGSIZE;
		memset(fw->dbg,0,bytes);
		*h1=(hfi1_debug_hdr){.hdr={.size=(uint32_t)bytes,.type=HFI1_MSG_SYS_DEBUG},.msg_size=(uint32_t)len};
		memcpy(h1+1,text,len);
		return put(fw,VCODEC_QUEUE_DBG,fw->dbg,bytes);
	}
	hdr=(hfi2_debug_header*)fw->dbg;
	/* The firmware puts one marker byte before the text. */
	bytes=round_up(sizeof(*hdr)+1+len+1,4);
	if(bytes>VCODEC_PKT_MAX)return EMSGSIZE;
	memset(fw->dbg,0,bytes);
	hdr->size=(uint32_t)bytes;
	((char*)fw->dbg)[sizeof(*hdr)]='$';
	memcpy((char*)fw->dbg+sizeof(*hdr)+1,text,len);
	return put(fw,VCODEC_QUEUE_DBG,fw->dbg,bytes);
}

void vcodec_fakefw_irq(vcodec_fakefw*fw,uint32_t status){
	if(fw)raise_irq(fw,status);
}

unsigned vcodec_fakefw_count(vcodec_fakefw*fw){
	return fw?fw->count:0;
}

const vcodec_fakefw_cmd*vcodec_fakefw_cmd_at(vcodec_fakefw*fw,unsigned index){
	if(!fw||index>=fw->count||fw->count-index>VCODEC_FAKEFW_LOG)return NULL;
	return &fw->log[index%VCODEC_FAKEFW_LOG];
}

void vcodec_fakefw_reset_log(vcodec_fakefw*fw){
	if(fw)fw->count=0;
}

vcodec_fakefw_stats vcodec_fakefw_get_stats(vcodec_fakefw*fw){
	return fw?fw->stats:(vcodec_fakefw_stats){0};
}

void vcodec_fakefw_decoder(vcodec_fakefw*fw,uint32_t width,uint32_t height,uint32_t frame_bytes){
	if(!fw)return;
	fw->dec.on=true;
	fw->dec.width=width;
	fw->dec.height=height;
	fw->dec.frame_bytes=frame_bytes?:1;
}

void vcodec_fakefw_encoder(vcodec_fakefw*fw,uint32_t coded_bytes,uint32_t out_req){
	if(!fw)return;
	fw->dec.on=true;
	fw->dec.enc_bytes=coded_bytes;
	fw->dec.enc_out_req=out_req;
}

void vcodec_fakefw_encoder_overflow(vcodec_fakefw*fw){
	if(fw)fw->dec.enc_overflow=true;
}

void vcodec_fakefw_stream(vcodec_fakefw*fw,uint32_t width,uint32_t height){
	if(!fw)return;
	fw->dec.width=width;
	fw->dec.height=height;
}

void vcodec_fakefw_scratch(vcodec_fakefw*fw,uint32_t size,uint32_t count){
	if(!fw)return;
	fw->dec.scratch_size=size;
	fw->dec.scratch_count=count;
}

void vcodec_fakefw_lose_release(vcodec_fakefw*fw,bool lose){
	if(!fw)return;
	fw->dec.lose_release=lose;
	if(!lose)fw->dec.unreleased=0;
}

void vcodec_fakefw_hold(vcodec_fakefw*fw,bool hold){
	if(fw)fw->dec.hold=hold;
}

unsigned vcodec_fakefw_live_maps(vcodec_fakefw*fw){
	unsigned n=0;
	if(!fw)return 0;
	spinlock_lock(&fw->map_lock);
	for(unsigned i=0;i<FAKE_MAPS;i++)n+=fw->maps[i].live;
	spinlock_unlock(&fw->map_lock);
	return n;
}
