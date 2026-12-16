// SPDX-License-Identifier: GPL-2.0-only
/* Selftest firmware: HFI gen1 or gen2 over plain memory, driven by the doorbell. */
#include<defines.h>
#include<errno.h>
#include<stdlib.h>
#include<string.h>
#include"fakefw.h"
#include"hfi-gen1.h"
#include"hfi-gen2.h"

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
	}else if(session){
		o[2]=session_id;
		o[3]=error;
		n=4;
		if(type==HFI1_MSG_SYS_SESSION_INIT||type==HFI1_MSG_SESSION_FLUSH||type==HFI1_MSG_SESSION_RELEASE_BUFFERS)n=5;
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
		if(!scripted&&!hfi1_answer(w[1]))continue;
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

vcodec_fakefw*vcodec_fakefw_create(vcodec_core*core){
	vcodec_fakefw*fw;
	bool gen1=core&&core->soc&&core->soc->hfi==VCODEC_HFI_GEN1;
	const vcodec_queue_layout*layout=gen1?&fake_layout1:&fake_layout2;
	size_t size=vcodec_queue_mem_size(layout);
	if(!core||!core->soc||core->queue_mem)return NULL;
	if(!(fw=calloc(1,sizeof(*fw))))return NULL;
	if(!(core->queue_mem=calloc(1,size))){
		free(fw);
		return NULL;
	}
	fw->core=core;
	fw->gen1=gen1;
	spinlock_init(&fw->lock);
	core->queue_size=size;
	core->queue_iova=0x40000000U;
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
	core->queue_mem=NULL;
	core->vpu=NULL;
	core->vpu_data=NULL;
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
