// SPDX-License-Identifier: GPL-2.0-only
#define TAG "vcodec-core-test"
#include<defines.h>
#include<errno.h>
#include<stdlib.h>
#include<string.h>
#include<kernel/core/log.h>
#include<kernel/core/kernel.h>
#include<kernel/time/timer.h>
#include<kernel/tests/selftest.h>
#include"../../drivers/media/qcom/vcodec/fakefw.h"
#include"../../drivers/media/qcom/vcodec/hfi-gen1.h"
#include"../../drivers/media/qcom/vcodec/hfi-gen2.h"

/* One HFI generation as the flows below see it through the fake firmware. */
typedef struct gen{
	const char*name;
	const vcodec_soc*soc;
	uint32_t init,version;		/* command types of system init and the version query */
	unsigned boot_cmds;		/* commands system init sends */
	bool packet_ids;		/* late answers can be told from current ones */
	int(*quiet)(void*buf,size_t cap);	/* a command nobody answers */
	bool sessions;
	/* What the session flow sends, as the firmware logs it. */
	uint32_t open[3];
	uint32_t prop,prop_arg;		/* a resolution set on the bitstream port */
	uint32_t subscribe;
	uint32_t start[2];
	uint32_t queue;			/* a bitstream buffer */
	vcodec_buf_kind internal;
	uint32_t internal_cmd;
	uint32_t drain,drain_answer;
	uint32_t refuse;		/* a start command to refuse */
	uint32_t resume;
	uint32_t stop[2];
	uint32_t close;
	unsigned encode_props;		/* commands for profile/level, bitrate, rate control, GOP */
	vcodec_prop unsupported;
}gen;

static const gen*g;
static unsigned passed,failed;

#define CHECK(cond,what) do{if(cond)passed++;else{failed++;log_error("FAIL: %s: %s",g->name,what);}}while(0)

static int quiet2(void*buf,size_t cap){
	const uint32_t on=1;
	int r;
	if((r=hfi2_begin(buf,cap,0,1)))return r;
	return hfi2_append(buf,cap,&(hfi2_packet){.type=HFI2_PROP_INTRA_FRAME_POWER_COLLAPSE,.payload_info=HFI2_PAYLOAD_U32},&on,4);
}

static int quiet1(void*buf,size_t cap){
	const uint32_t off=0;
	return hfi1_cmd_property(buf,cap,0,HFI1_PROPERTY_SYS_IDLE_INDICATOR,&off,1);
}

static const gen gens[]={
	{
		.name="gen2",.soc=&vcodec_soc_sm8750,.init=HFI2_CMD_INIT,.version=HFI2_PROP_IMAGE_VERSION,.boot_cmds=1,
		.packet_ids=true,.quiet=quiet2,.sessions=true,
		.open={HFI2_CMD_OPEN,HFI2_PROP_CODEC,HFI2_PROP_DEC_DEFAULT_HEADER},
		.prop=HFI2_PROP_BITSTREAM_RESOLUTION,.prop_arg=1920U<<16|1088,.subscribe=HFI2_CMD_SUBSCRIBE_MODE,
		.start={HFI2_CMD_START},.queue=HFI2_CMD_BUFFER,
		.internal=VCODEC_BUF_DPB,.internal_cmd=HFI2_CMD_BUFFER,
		.drain=HFI2_CMD_DRAIN,.drain_answer=HFI2_CMD_DRAIN,.refuse=HFI2_CMD_START,
		.resume=HFI2_CMD_RESUME,.stop={HFI2_CMD_STOP},.close=HFI2_CMD_CLOSE,
		.encode_props=5,.unsupported=VCODEC_PROP_CONTINUE_DATA,
	},
	{
		.name="gen1",.soc=&vcodec_soc_sdm845,.init=HFI1_CMD_SYS_INIT,.version=HFI1_CMD_SYS_GET_PROPERTY,.boot_cmds=3,
		.packet_ids=false,.quiet=quiet1,.sessions=true,
		.open={HFI1_CMD_SYS_SESSION_INIT},
		.prop=HFI1_CMD_SESSION_SET_PROPERTY,.prop_arg=HFI1_PROPERTY_PARAM_FRAME_SIZE,
		.subscribe=HFI1_CMD_SESSION_SET_PROPERTY,
		.start={HFI1_CMD_SESSION_LOAD_RESOURCES,HFI1_CMD_SESSION_START},
		.queue=HFI1_CMD_SESSION_EMPTY_BUFFER,
		.internal=VCODEC_BUF_SCRATCH,.internal_cmd=HFI1_CMD_SESSION_SET_BUFFERS,
		.drain=HFI1_CMD_SESSION_EMPTY_BUFFER,.drain_answer=HFI1_MSG_SESSION_EMPTY_BUFFER,
		.refuse=HFI1_CMD_SESSION_START,.resume=HFI1_CMD_SESSION_CONTINUE,
		.stop={HFI1_CMD_SESSION_STOP,HFI1_CMD_SESSION_RELEASE_RESOURCES},.close=HFI1_CMD_SYS_SESSION_END,
		.encode_props=4,.unsupported=VCODEC_PROP_CROP,
	},
};

static vcodec_core*start(vcodec_fakefw**fw){
	vcodec_core*core=calloc(1,sizeof(*core));
	if(!core)return NULL;
	core->soc=g->soc;
	if(!(*fw=vcodec_fakefw_create(core))){
		free(core);
		return NULL;
	}
	if(vcodec_hfi_init(core)||core->vpu->boot(core)){
		vcodec_fakefw_destroy(*fw);
		free(core);
		return NULL;
	}
	return core;
}

static void stop(vcodec_core*core,vcodec_fakefw*fw){
	vcodec_fakefw_destroy(fw);
	free(core);
}

static uint64_t runs(vcodec_core*core){
	vcodec_hfi_flush(core);
	return __atomic_load_n(&core->hfi.stats.runs,__ATOMIC_ACQUIRE);
}

static const vcodec_fakefw_cmd*last(vcodec_fakefw*fw){
	return vcodec_fakefw_cmd_at(fw,vcodec_fakefw_count(fw)-1);
}

static void boot_tests(void){
	vcodec_fakefw*fw;
	vcodec_core*core=start(&fw);
	const vcodec_fakefw_cmd*c;
	vcodec_fakefw_stats st;
	if(!core){CHECK(false,"start a core on the fake firmware");return;}
	CHECK(!core->hfi_ops->sys_init(core),"system init is answered");
	c=vcodec_fakefw_cmd_at(fw,0);
	CHECK(c&&c->type==g->init&&!c->session_id,"the firmware took system init first");
	if(g->soc->hfi==VCODEC_HFI_GEN2)
		CHECK(c&&c->arg[0]==HFI2_VIDEO_ARCH_LX&&
			c->flags==(HFI2_HOST_RESPONSE_REQUIRED|HFI2_HOST_INTR_REQUIRED|HFI2_HOST_NON_DISCARDABLE),
			"CMD_INIT asks for the LX architecture and an answer");
	else{
		CHECK(c&&c->arg[0]==HFI1_ARCH_OX,"SYS_INIT asks for the OX architecture");
		CHECK((c=vcodec_fakefw_cmd_at(fw,1))&&c->type==HFI1_CMD_SYS_SET_PROPERTY&&
			c->arg[0]==HFI1_PROPERTY_SYS_DEBUG_CONFIG&&c->arg[1]==(HFI1_DEBUG_MSG_ERROR|HFI1_DEBUG_MSG_FATAL)&&
			(c=vcodec_fakefw_cmd_at(fw,2))&&c->arg[0]==HFI1_PROPERTY_SYS_CODEC_POWER_PLANE_CTRL&&c->arg[1]==1,
			"then the debug and power collapse defaults, unanswered");
		CHECK(core->fw_caps.valid&&(core->fw_caps.dec_codecs&HFI1_CODEC_HEVC)&&
			core->fw_caps.enc_codecs==(HFI1_CODEC_H264|HFI1_CODEC_HEVC)&&core->fw_caps.max_sessions==16,
			"the codecs and session limit of sys init done are kept");
	}
	CHECK(vcodec_fakefw_count(fw)==g->boot_cmds,"system init sends what it should");
	CHECK(!core->hfi_ops->sys_image_version(core)&&!strcmp(core->fw_version,VCODEC_FAKEFW_VERSION),
		"the image version round trip stores the firmware's string");
	c=last(fw);
	CHECK(c&&c->type==g->version,"the version is asked as a property");
	st=vcodec_fakefw_get_stats(fw);
	CHECK(st.doorbells==g->boot_cmds+1&&!st.empty_doorbells&&!st.bad_commands&&st.replies==2,
		"each command rang once, after its index, and passed the firmware's checks");
	CHECK(!core->sys_errors&&core->hfi.stats.msgs==2,"two answers and no system error");
	stop(core,fw);
}

/* An answer to an older version request, refused, as the firmware would send it late. */
static int stale(void*buf,size_t cap,uint32_t packet_id){
	int r;
	if((r=hfi2_begin(buf,cap,0,99)))return r;
	return hfi2_append(buf,cap,&(hfi2_packet){.type=HFI2_PROP_IMAGE_VERSION,.packet_id=packet_id},NULL,0);
}

static void timeout_tests(void){
	vcodec_fakefw*fw;
	vcodec_core*core=start(&fw);
	uint32_t old[16];
	const vcodec_fakefw_cmd*c;
	uint64_t t;
	if(!core){CHECK(false,"start a core for the timeouts");return;}
	core->hfi.timeout_ms=50;
	vcodec_fakefw_expect(fw,g->init,VCODEC_FAKEFW_DROP,1);
	t=timer_read_milliseconds();
	CHECK(core->hfi_ops->sys_init(core)==ETIMEDOUT&&timer_read_milliseconds()-t>=50,"an unanswered command times out");
	CHECK(core->hfi.stats.timeouts==1&&!core->sys_errors,"a timeout is counted, and is no system error by itself");
	CHECK(!core->hfi_ops->sys_init(core),"the next command is answered");
	vcodec_fakefw_expect(fw,g->version,VCODEC_FAKEFW_DROP,1);
	CHECK(core->hfi_ops->sys_image_version(core)==ETIMEDOUT,"an unanswered property times out");
	/* Gen1 carries no packet ids: only gen2 can tell a late answer from the current one. */
	if(g->packet_ids){
		c=last(fw);
		if(!c||stale(old,sizeof(old),c->packet_id)||vcodec_fakefw_push(fw,old,old[0],false))
			CHECK(false,"queue a late answer");
		CHECK(!core->hfi_ops->sys_image_version(core),"a late answer to an older request is not taken for the new one");
	}
	stop(core,fw);
}

static void refuse_tests(void){
	vcodec_fakefw*fw;
	vcodec_core*core=start(&fw);
	if(!core){CHECK(false,"start a core for a refusal");return;}
	vcodec_fakefw_expect(fw,g->init,VCODEC_FAKEFW_REFUSE,1);
	CHECK(core->hfi_ops->sys_init(core)==EIO&&!core->sys_errors,"a command answered without success is EIO");
	vcodec_fakefw_expect(fw,g->version,VCODEC_FAKEFW_REFUSE,1);
	CHECK(core->hfi_ops->sys_image_version(core)==EIO&&!core->fw_version[0],"a refused version stores nothing");
	stop(core,fw);
}

typedef void(*breaker)(vcodec_core*core,vcodec_fakefw*fw);

static void corrupt_answer(vcodec_core*core,vcodec_fakefw*fw){
	vcodec_fakefw_expect(fw,g->version,VCODEC_FAKEFW_CORRUPT,1);
	CHECK(core->hfi_ops->sys_image_version(core)==ESHUTDOWN,"a waiter sees the system error a corrupt answer raised");
}

static void error_packet(vcodec_core*core,vcodec_fakefw*fw){
	vcodec_fakefw_expect(fw,g->version,VCODEC_FAKEFW_SYS_ERROR,1);
	CHECK(core->hfi_ops->sys_image_version(core)==ESHUTDOWN,"a waiter sees the firmware's system error");
}

static void watchdog(vcodec_core*core,vcodec_fakefw*fw){
	vcodec_fakefw_expect(fw,g->version,VCODEC_FAKEFW_WATCHDOG,1);
	CHECK(core->hfi_ops->sys_image_version(core)==ESHUTDOWN,"a waiter sees the watchdog");
}

static void bad_index(vcodec_core*core,vcodec_fakefw*fw){
	core->queues[VCODEC_QUEUE_MSG].hdr->write_idx=core->queues[VCODEC_QUEUE_MSG].dwords;
	vcodec_fakefw_irq(fw,VCODEC_IRQ_MSG);
	vcodec_hfi_flush(core);
}

/* A message outside the protocol: an unknown gen2 property, an unknown gen1 type. */
static void unknown_msg(vcodec_core*core,vcodec_fakefw*fw){
	uint32_t msg[32];
	const uint32_t v=1;
	if(core->soc->hfi==VCODEC_HFI_GEN1){
		if(vcodec_fakefw_push(fw,(uint32_t[]){12,0x7f0000U,0},12,true))CHECK(false,"push an unknown message");
	}else if(hfi2_begin(msg,sizeof(msg),0,1)||
		hfi2_append(msg,sizeof(msg),&(hfi2_packet){.type=0x03000fffU,.payload_info=HFI2_PAYLOAD_U32},&v,4)||
		vcodec_fakefw_push(fw,msg,msg[0],true))CHECK(false,"push an unknown property");
}

/* A known message that breaks its schema: a gen2 property's payload type, gen1 capabilities run past the end. */
static void bad_schema(vcodec_core*core,vcodec_fakefw*fw){
	uint32_t msg[32];
	const uint32_t v=5;
	if(core->soc->hfi==VCODEC_HFI_GEN1){
		const uint32_t init[]={24,HFI1_MSG_SYS_INIT,0,1,HFI1_PROPERTY_PARAM_CAPABILITY_SUPPORTED,100};
		if(vcodec_fakefw_push(fw,init,sizeof(init),true))CHECK(false,"push a malformed init answer");
	}else if(hfi2_begin(msg,sizeof(msg),0,1)||
		hfi2_append(msg,sizeof(msg),&(hfi2_packet){.type=HFI2_PROP_LEVEL,.payload_info=HFI2_PAYLOAD_32_PACKED},&v,4)||
		vcodec_fakefw_push(fw,msg,msg[0],true))CHECK(false,"push a mistyped property");
}

static void sys_error_tests(void){
	static const struct{breaker fn;int error;const char*what;}cases[]={
		{unknown_msg,EPROTO,"a message type outside the protocol is a system error (EPROTO)"},
		{bad_schema,EPROTO,"a message that breaks its type's schema is a system error (EPROTO)"},
		{corrupt_answer,EPROTO,"a message that disagrees with its own sizes is reported as EPROTO"},
		{error_packet,EIO,"a system error from the firmware is reported as EIO"},
		{watchdog,ETIMEDOUT,"the watchdog interrupt is reported as ETIMEDOUT"},
		{bad_index,EPROTO,"a message queue index outside the ring is reported as EPROTO"},
	};
	for(size_t i=0;i<ARRAY_SIZE(cases);i++){
		vcodec_fakefw*fw;
		vcodec_core*core=start(&fw);
		uint32_t pkt[24];
		if(!core){CHECK(false,"start a core for a system error");continue;}
		CHECK(!core->hfi_ops->sys_init(core),"boot before the system error");
		cases[i].fn(core,fw);
		vcodec_hfi_flush(core);
		CHECK(core->sys_errors==1&&core->state==VCODEC_CORE_FAILED&&core->error==cases[i].error,cases[i].what);
		CHECK(core->hfi_ops->sys_init(core)==ESHUTDOWN,"no command is sent after a system error");
		CHECK(!g->quiet(pkt,sizeof(pkt))&&vcodec_hfi_send(core,pkt,pkt[0])==ESHUTDOWN,"the queues stay closed until a reset");
		vcodec_hfi_sys_error(core,EIO);
		CHECK(core->sys_errors==1&&core->error==cases[i].error,"the first system error is the one reported");
		stop(core,fw);
	}
}

static char trace[128];
static unsigned ntrace;
static void record(char step){if(ntrace<sizeof(trace)-1)trace[ntrace++]=step,trace[ntrace]=0;}

/* A1 on the transport: the doorbell rings only after the write index and its mb. */
static void doorbell_order_tests(void){
	vcodec_fakefw*fw;
	vcodec_core*core=start(&fw);
	uint32_t pkt[24];
	if(!core){CHECK(false,"start a core for the doorbell order");return;}
	CHECK(!core->hfi_ops->sys_init(core),"boot");
	ntrace=0;trace[0]=0;
	vcodec_queue_trace_hook=record;
	CHECK(!g->quiet(pkt,sizeof(pkt))&&!vcodec_hfi_send(core,pkt,pkt[0])&&!strncmp(trace,"rpwimd",6),
		"a command: payload, wmb, write index, mb, then the doorbell");
	vcodec_queue_trace_hook=NULL;
	stop(core,fw);
}

static void idle_tests(void){
	vcodec_fakefw*fw;
	vcodec_core*core=start(&fw);
	uint32_t pkt[24];
	uint64_t before;
	unsigned irqs,cmds;
	if(!core){CHECK(false,"start a core for the idle checks");return;}
	CHECK(!core->hfi_ops->sys_init(core)&&!core->hfi_ops->sys_image_version(core),"boot");
	before=runs(core);
	irqs=vcodec_fakefw_get_stats(fw).irqs;
	msleep(200);
	CHECK(runs(core)==before&&vcodec_fakefw_get_stats(fw).irqs==irqs,"an idle core does not run its worker");
	cmds=vcodec_fakefw_count(fw);
	if(g->quiet(pkt,sizeof(pkt)))CHECK(false,"build a command without an answer");
	CHECK(!vcodec_hfi_send(core,pkt,pkt[0])&&vcodec_fakefw_count(fw)==cmds+1&&runs(core)==before,
		"a command without an answer wakes nothing");
	vcodec_hfi_kick(core);
	CHECK(runs(core)==before+1,"a submitter's kick runs the worker once");
	vcodec_fakefw_irq(fw,VCODEC_IRQ_MSG);
	CHECK(runs(core)==before+2,"an interrupt runs the worker once");
	stop(core,fw);
}

/* Gen1 rings only when the firmware asked for it, and after a read for a writer that waits. */
static void doorbell_tests(void){
	vcodec_fakefw*fw;
	vcodec_core*core;
	uint32_t pkt[24];
	unsigned bells,cmds;
	if(g->soc->hfi!=VCODEC_HFI_GEN1)return;
	if(!(core=start(&fw))){CHECK(false,"start a core for the doorbell rules");return;}
	CHECK(!core->hfi_ops->sys_init(core),"boot");
	core->queues[VCODEC_QUEUE_CMD].hdr->rx_req=0;
	bells=vcodec_fakefw_get_stats(fw).doorbells;
	cmds=vcodec_fakefw_count(fw);
	CHECK(!g->quiet(pkt,sizeof(pkt))&&!vcodec_hfi_send(core,pkt,pkt[0])&&
		vcodec_fakefw_get_stats(fw).doorbells==bells&&vcodec_fakefw_count(fw)==cmds,
		"without the firmware's request the command waits unrung");
	core->queues[VCODEC_QUEUE_CMD].hdr->rx_req=1;
	CHECK(!g->quiet(pkt,sizeof(pkt))&&!vcodec_hfi_send(core,pkt,pkt[0])&&
		vcodec_fakefw_get_stats(fw).doorbells==bells+1&&vcodec_fakefw_count(fw)==cmds+2,
		"with it, the next doorbell takes both");
	if(vcodec_fakefw_push(fw,(uint32_t[]){8,HFI1_MSG_SYS_IDLE},8,false))CHECK(false,"push a message");
	/* The firmware found the queue full before this one: it waits for room. */
	core->queues[VCODEC_QUEUE_MSG].hdr->tx_req=1;
	bells=vcodec_fakefw_get_stats(fw).doorbells;
	vcodec_fakefw_irq(fw,VCODEC_IRQ_MSG);
	vcodec_hfi_flush(core);
	CHECK(vcodec_fakefw_get_stats(fw).doorbells==bells+1&&!core->sys_errors,
		"a writer that waits for room gets the doorbell after the read");
	stop(core,fw);
}

static void debug_tests(void){
	vcodec_fakefw*fw;
	vcodec_core*core=start(&fw);
	unsigned put=0;
	if(!core){CHECK(false,"start a core for the debug queue");return;}
	for(unsigned i=0;i<30;i++)put+=!vcodec_fakefw_debug(fw,"line");
	vcodec_fakefw_irq(fw,VCODEC_IRQ_MSG);
	vcodec_hfi_flush(core);
	CHECK(put==30&&core->hfi.stats.dbg_logged==20&&core->hfi.stats.dbg_suppressed==10,
		"debug lines are rate limited to twenty a second");
	CHECK(!core->sys_errors,"debug traffic is no error");
	stop(core,fw);
}

static unsigned delivered;
static uint32_t delivered_type;

static void record_msg(vcodec_inst*inst,const void*msg,size_t size){
	(void)inst;
	delivered++;
	if(g->soc->hfi==VCODEC_HFI_GEN1){
		if(size>=8)delivered_type=((const uint32_t*)msg)[1];
	}else{
		const hfi2_packet*pkt;
		size_t at=sizeof(hfi2_header);
		if((pkt=hfi2_packet_at(msg,size,&at)))delivered_type=pkt->type;
	}
}

/* The commands logged from index at on are exactly types[] (up to max, zero ends it). */
static bool sent(vcodec_fakefw*fw,unsigned at,const uint32_t*types,unsigned max){
	unsigned n=0;
	while(n<max&&types[n])n++;
	if(vcodec_fakefw_count(fw)!=at+n)return false;
	for(unsigned i=0;i<n;i++){
		const vcodec_fakefw_cmd*c=vcodec_fakefw_cmd_at(fw,at+i);
		if(!c||c->type!=types[i]||c->session_id!=0x5e55)return false;
	}
	return true;
}

static void session_tests(void){
	static const vcodec_prop psc[]={VCODEC_PROP_RESOLUTION,VCODEC_PROP_CROP,VCODEC_PROP_BIT_DEPTH};
	const uint32_t res=1920U<<16|1088;
	vcodec_fakefw*fw;
	vcodec_core*core;
	vcodec_inst inst={.session_id=0x5e55,.codec="hevc",.direction=VCODEC_DECODE,.hfi_msg=record_msg};
	vcodec_hfi_buf b={.type=VCODEC_BUF_BITSTREAM,.index=2,.iova=0x80000000,.size=0x10000,.data_size=0x1234,.timestamp=33000};
	const vcodec_hfi_ops*ops;
	unsigned at;
	if(!g->sessions)return;
	if(!(core=start(&fw))){CHECK(false,"start a core for a session");return;}
	ops=core->hfi_ops;
	inst.core=core;
	CHECK(!ops->sys_init(core),"boot before the session");
	vcodec_hfi_attach(core,&inst);
	at=vcodec_fakefw_count(fw);
	delivered=0;
	CHECK(!ops->session_open(&inst)&&sent(fw,at,g->open,ARRAY_SIZE(g->open)),"a session opens");
	vcodec_hfi_flush(core);
	CHECK(delivered==1,"the session sees the answer to its open");
	at=vcodec_fakefw_count(fw);
	CHECK(!ops->session_set_prop(&inst,VCODEC_PORT_BITSTREAM,VCODEC_PROP_RESOLUTION,&res,1)&&
		sent(fw,at,&g->prop,1)&&vcodec_fakefw_cmd_at(fw,at)->arg[0]==g->prop_arg,
		"a resolution goes out as the generation sets it");
	CHECK(ops->session_set_prop(&inst,VCODEC_PORT_BITSTREAM,VCODEC_PROP_RESOLUTION,&res,2)==EINVAL&&
		ops->session_set_prop(&inst,VCODEC_PORT_BITSTREAM,(vcodec_prop)99,&res,1)!=0,
		"a property of the wrong width, or unknown, is refused");
	at=vcodec_fakefw_count(fw);
	CHECK(!ops->session_subscribe(&inst,VCODEC_PORT_BITSTREAM,true,psc,ARRAY_SIZE(psc))&&sent(fw,at,&g->subscribe,1),
		"settings changes are asked for");
	at=vcodec_fakefw_count(fw);
	CHECK(!ops->session_start(&inst,VCODEC_PORT_BITSTREAM)&&sent(fw,at,g->start,ARRAY_SIZE(g->start)),"the session starts");
	at=vcodec_fakefw_count(fw);
	CHECK(!ops->session_queue(&inst,&b)&&sent(fw,at,&g->queue,1),"a bitstream buffer is queued without waiting");
	b.type=g->internal;
	at=vcodec_fakefw_count(fw);
	CHECK(!ops->session_queue(&inst,&b)&&sent(fw,at,&g->internal_cmd,1),"an internal buffer is handed over");
	b.type=(vcodec_buf_kind)99;
	CHECK(ops->session_queue(&inst,&b)==EINVAL,"an unknown buffer kind is refused");
	vcodec_hfi_flush(core);
	delivered=0;
	at=vcodec_fakefw_count(fw);
	CHECK(!ops->session_drain(&inst)&&sent(fw,at,&g->drain,1),"a decoder drains its input");
	vcodec_hfi_flush(core);
	CHECK(delivered==1&&delivered_type==g->drain_answer,"the drain's answer reaches the session");
	vcodec_fakefw_expect(fw,g->refuse,VCODEC_FAKEFW_REFUSE,1);
	CHECK(ops->session_start(&inst,VCODEC_PORT_RAW)==EIO,"a refused start is EIO");
	at=vcodec_fakefw_count(fw);
	CHECK(!ops->session_resume(&inst,VCODEC_PORT_RAW)&&sent(fw,at,&g->resume,1),"the session goes on after a settings change");
	at=vcodec_fakefw_count(fw);
	CHECK(!ops->session_stop(&inst,VCODEC_PORT_BITSTREAM)&&sent(fw,at,g->stop,ARRAY_SIZE(g->stop)),"the session stops");
	at=vcodec_fakefw_count(fw);
	CHECK(!ops->session_close(&inst)&&sent(fw,at,&g->close,1),"and closes");
	vcodec_hfi_detach(core,&inst);
	vcodec_hfi_flush(core);
	CHECK(core->hfi.stats.orphans==0&&!core->sys_errors,"every answer found its session");
	inst.codec="av2";
	CHECK(ops->session_open(&inst)==EINVAL,"a codec the generation has no id for is refused");
	inst.codec="hevc";
	at=vcodec_fakefw_count(fw);
	CHECK(!ops->session_set_prop(&inst,VCODEC_PORT_BITSTREAM,VCODEC_PROP_PROFILE_LEVEL,(const uint32_t[]){1,0x40},2)&&
		!ops->session_set_prop(&inst,VCODEC_PORT_BITSTREAM,VCODEC_PROP_BITRATE,(const uint32_t[]){4000000},1)&&
		!ops->session_set_prop(&inst,VCODEC_PORT_BITSTREAM,VCODEC_PROP_RATE_CONTROL,(const uint32_t[]){VCODEC_RC_CBR},1)&&
		!ops->session_set_prop(&inst,VCODEC_PORT_BITSTREAM,VCODEC_PROP_GOP,(const uint32_t[]){30},1)&&
		vcodec_fakefw_count(fw)==at+g->encode_props,"profile, level, bitrate, rate control and GOP go out");
	CHECK(ops->session_set_prop(&inst,VCODEC_PORT_BITSTREAM,g->unsupported,(const uint32_t[]){1},1)==ENOTSUP,
		"a property the generation has no equivalent of is ENOTSUP");
	CHECK(!vcodec_fakefw_get_stats(fw).bad_commands,"every session command passed the firmware's checks");
	stop(core,fw);
}

/* A message for a session nobody attached reaches nobody. */
static void orphan_tests(void){
	vcodec_fakefw*fw;
	vcodec_core*core=start(&fw);
	uint32_t msg[16];
	if(!core){CHECK(false,"start a core for an orphan");return;}
	if(g->soc->hfi==VCODEC_HFI_GEN1)memcpy(msg,(uint32_t[]){16,HFI1_MSG_SESSION_START,0x77,0},16);
	else if(hfi2_begin(msg,sizeof(msg),0x77,1)||
		hfi2_append(msg,sizeof(msg),&(hfi2_packet){.type=HFI2_INFO_DATA_CORRUPT,.flags=HFI2_FW_INFORMATION},NULL,0))
		CHECK(false,"build an event");
	if(vcodec_fakefw_push(fw,msg,msg[0],true))CHECK(false,"push an event");
	vcodec_hfi_flush(core);
	CHECK(core->hfi.stats.orphans==1&&!core->sys_errors,"a message for no session is dropped, and is no error");
	stop(core,fw);
}

extern void(*vcodec_test_send_hook)(vcodec_core*core);

typedef enum late{LATE_DEINIT,LATE_RESTART,LATE_COLLAPSE}late;
static late late_case;

/* The sender is past the unlocked checks and not yet under send_lock. */
static void change_in_send(vcodec_core*core){
	vcodec_test_send_hook=NULL;
	if(late_case==LATE_COLLAPSE){
		__atomic_store_n(&core->hfi.collapsed,true,__ATOMIC_RELEASE);
		return;
	}
	vcodec_hfi_deinit(core);
	if(late_case==LATE_RESTART&&vcodec_hfi_init(core))CHECK(false,"restart the transport");
}

/* A teardown, a restart or a collapse that came before the sender got send_lock still stops it. */
static void late_send_tests(late which){
	vcodec_fakefw*fw;
	vcodec_core*core=start(&fw);
	uint32_t msg[64]={0};
	int r,want=which==LATE_DEINIT?ENODEV:which==LATE_RESTART?ESHUTDOWN:EAGAIN;
	if(!core){CHECK(false,"start a core for a late send");return;}
	/* A restart is for a session's command; the others hold for a system command too. */
	if(which!=LATE_RESTART)r=g->quiet(msg,sizeof(msg));
	else if(g->soc->hfi==VCODEC_HFI_GEN1){
		memcpy(msg,(uint32_t[]){12,HFI1_CMD_SESSION_START,1},12);
		r=0;
	}else if(!(r=hfi2_begin(msg,sizeof(msg),1,1)))r=hfi2_append(msg,sizeof(msg),&(hfi2_packet){.type=HFI2_CMD_START},NULL,0);
	CHECK(!r,"build a command");
	core->next_session=1;
	vcodec_fakefw_reset_log(fw);
	late_case=which;
	vcodec_test_send_hook=change_in_send;
	r=vcodec_hfi_session_send(core,which==LATE_RESTART?1:0,msg,msg[0]);
	vcodec_test_send_hook=NULL;
	CHECK(r==want&&!vcodec_fakefw_count(fw),
		which==LATE_DEINIT?"a send that lost to the deinit is refused, the firmware hears nothing":
		which==LATE_RESTART?"a session of before a restart is not sent for after it":
		"a send that lost to a collapse is refused, without a doorbell");
	stop(core,fw);
}

extern void(*vcodec_test_wait_hook)(vcodec_core*core);
static bool waiter_listed;

static void saw_waiter(vcodec_core*core){
	(void)core;
	vcodec_test_wait_hook=NULL;
	waiter_listed=true;
}

/* Stopped with no system error, as before a restart: no waiter goes on, and a restart ends one it finds. */
static void stopped_waiter_tests(void){
	vcodec_fakefw*fw;
	vcodec_core*core=start(&fw);
	vcodec_hfi_wait w;
	uint32_t msg[64]={0};
	int r;
	if(!core){CHECK(false,"start a core to stop");return;}
	CHECK(!g->quiet(msg,sizeof(msg)),"build a command");
	vcodec_hfi_deinit(core);
	vcodec_hfi_wait_init(&w,1,0,VCODEC_PORT_ANY,0);
	waiter_listed=false;
	vcodec_test_wait_hook=saw_waiter;
	r=vcodec_hfi_call(core,&w,msg,msg[0]);
	vcodec_test_wait_hook=NULL;
	CHECK(r==ENODEV&&!waiter_listed&&!core->hfi.waiters,"a call on a stopped transport puts no waiter on the list");
	vcodec_hfi_wait_init(&w,1,0,VCODEC_PORT_ANY,0);
	core->hfi.waiters=&w;
	CHECK(!vcodec_hfi_init(core),"restart the transport");
	CHECK(!wait_for_completion_timeout(&w.done,1000)&&w.result==ESHUTDOWN&&!core->hfi.waiters,
		"a restart ends a waiter left on the list, not drops it");
	stop(core,fw);
}

static int vcodec_core_selftest(void){
	passed=failed=0;
	for(size_t i=0;i<ARRAY_SIZE(gens);i++){
		g=&gens[i];
		boot_tests();
		timeout_tests();
		refuse_tests();
		sys_error_tests();
		idle_tests();
		doorbell_order_tests();
		doorbell_tests();
		debug_tests();
		session_tests();
		orphan_tests();
		late_send_tests(LATE_DEINIT);
		late_send_tests(LATE_RESTART);
		late_send_tests(LATE_COLLAPSE);
		stopped_waiter_tests();
	}
	log_info("vcodec core: %u passed, %u failed",passed,failed);
	return failed?EIO:0;
}

REGISTER_DRIVER_SELFTEST(qcom_vcodec_core,"qcom-vcodec-core","Qualcomm video codec transport and core on a fake firmware",
	vcodec_core_selftest,SELFTEST_DEFAULT);
