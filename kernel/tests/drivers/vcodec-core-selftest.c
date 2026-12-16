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
#include"../../drivers/media/qcom/vcodec/hfi-gen2.h"

#define CHECK(cond,what) do{if(cond)passed++;else{failed++;log_error("FAIL: %s",what);}}while(0)

static unsigned passed,failed;

static vcodec_core*start(vcodec_fakefw**fw){
	vcodec_core*core=calloc(1,sizeof(*core));
	if(!core)return NULL;
	core->soc=&vcodec_soc_sm8750;
	if(!(*fw=vcodec_fakefw_create(core))){
		free(core);
		return NULL;
	}
	if(vcodec_hfi_init(core)){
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

static void boot_tests(void){
	vcodec_fakefw*fw;
	vcodec_core*core=start(&fw);
	const vcodec_fakefw_cmd*c;
	vcodec_fakefw_stats st;
	if(!core){CHECK(false,"start a core on the fake firmware");return;}
	CHECK(!core->hfi_ops->sys_init(core),"system init is answered");
	c=vcodec_fakefw_cmd_at(fw,0);
	CHECK(c&&c->type==HFI2_CMD_INIT&&!c->session_id&&c->arg[0]==HFI2_VIDEO_ARCH_LX&&
		c->flags==(HFI2_HOST_RESPONSE_REQUIRED|HFI2_HOST_INTR_REQUIRED|HFI2_HOST_NON_DISCARDABLE),
		"the firmware took CMD_INIT for the LX architecture");
	CHECK(!core->hfi_ops->sys_image_version(core)&&!strcmp(core->fw_version,VCODEC_FAKEFW_VERSION),
		"the image version round trip stores the firmware's string");
	c=vcodec_fakefw_cmd_at(fw,1);
	CHECK(c&&c->type==HFI2_PROP_IMAGE_VERSION&&(c->flags&HFI2_HOST_GET_PROPERTY),"the version is asked as a property");
	st=vcodec_fakefw_get_stats(fw);
	CHECK(st.doorbells==2&&!st.empty_doorbells&&!st.bad_commands&&st.replies==2,
		"each command rang once, after its index, and passed the firmware's checks");
	CHECK(!core->sys_errors&&core->hfi.stats.msgs==2,"two answers and no system error");
	stop(core,fw);
}

static void timeout_tests(void){
	vcodec_fakefw*fw;
	vcodec_core*core=start(&fw);
	uint8_t stale[64];
	const vcodec_fakefw_cmd*c;
	uint64_t t;
	if(!core){CHECK(false,"start a core for the timeouts");return;}
	core->hfi.timeout_ms=50;
	vcodec_fakefw_expect(fw,HFI2_CMD_INIT,VCODEC_FAKEFW_DROP,1);
	t=timer_read_milliseconds();
	CHECK(core->hfi_ops->sys_init(core)==ETIMEDOUT&&timer_read_milliseconds()-t>=50,"an unanswered command times out");
	CHECK(core->hfi.stats.timeouts==1&&!core->sys_errors,"a timeout is counted, and is no system error by itself");
	CHECK(!core->hfi_ops->sys_init(core),"the next command is answered");
	vcodec_fakefw_expect(fw,HFI2_PROP_IMAGE_VERSION,VCODEC_FAKEFW_DROP,1);
	CHECK(core->hfi_ops->sys_image_version(core)==ETIMEDOUT,"an unanswered property times out");
	c=vcodec_fakefw_cmd_at(fw,vcodec_fakefw_count(fw)-1);
	/* Its refusal arrives late, ahead of the answer to the next request. */
	if(!c||hfi2_begin(stale,sizeof(stale),0,99)||
	   hfi2_append(stale,sizeof(stale),&(hfi2_packet){.type=HFI2_PROP_IMAGE_VERSION,.packet_id=c->packet_id},NULL,0)||
	   vcodec_fakefw_push(fw,stale,((hfi2_header*)stale)->size,false))
		CHECK(false,"queue a late answer");
	CHECK(!core->hfi_ops->sys_image_version(core),"a late answer to an older request is not taken for the new one");
	stop(core,fw);
}

static void refuse_tests(void){
	vcodec_fakefw*fw;
	vcodec_core*core=start(&fw);
	if(!core){CHECK(false,"start a core for a refusal");return;}
	vcodec_fakefw_expect(fw,HFI2_CMD_INIT,VCODEC_FAKEFW_REFUSE,1);
	CHECK(core->hfi_ops->sys_init(core)==EIO&&!core->sys_errors,"a command answered without success is EIO");
	stop(core,fw);
}

typedef void(*breaker)(vcodec_core*core,vcodec_fakefw*fw);

static void corrupt_answer(vcodec_core*core,vcodec_fakefw*fw){
	vcodec_fakefw_expect(fw,HFI2_PROP_IMAGE_VERSION,VCODEC_FAKEFW_CORRUPT,1);
	CHECK(core->hfi_ops->sys_image_version(core)==ESHUTDOWN,"a waiter sees the system error a corrupt answer raised");
}

static void error_packet(vcodec_core*core,vcodec_fakefw*fw){
	vcodec_fakefw_expect(fw,HFI2_PROP_IMAGE_VERSION,VCODEC_FAKEFW_SYS_ERROR,1);
	CHECK(core->hfi_ops->sys_image_version(core)==ESHUTDOWN,"a waiter sees the firmware's system error");
}

static void watchdog(vcodec_core*core,vcodec_fakefw*fw){
	vcodec_fakefw_expect(fw,HFI2_PROP_IMAGE_VERSION,VCODEC_FAKEFW_WATCHDOG,1);
	CHECK(core->hfi_ops->sys_image_version(core)==ESHUTDOWN,"a waiter sees the watchdog");
}

static void bad_index(vcodec_core*core,vcodec_fakefw*fw){
	core->queues[VCODEC_QUEUE_MSG].hdr->write_idx=core->queues[VCODEC_QUEUE_MSG].dwords;
	vcodec_fakefw_irq(fw,VCODEC_IRQ_MSG);
	vcodec_hfi_flush(core);
}

static void sys_error_tests(void){
	static const struct{breaker fn;int error;const char*what;}cases[]={
		{corrupt_answer,EPROTO,"a message whose packets disagree with its header is reported as EPROTO"},
		{error_packet,EIO,"a system error packet is reported as EIO"},
		{watchdog,ETIMEDOUT,"the watchdog interrupt is reported as ETIMEDOUT"},
		{bad_index,EPROTO,"a message queue index outside the ring is reported as EPROTO"},
	};
	for(size_t i=0;i<ARRAY_SIZE(cases);i++){
		vcodec_fakefw*fw;
		vcodec_core*core=start(&fw);
		uint8_t pkt[64];
		if(!core){CHECK(false,"start a core for a system error");continue;}
		CHECK(!core->hfi_ops->sys_init(core),"boot before the system error");
		cases[i].fn(core,fw);
		vcodec_hfi_flush(core);
		CHECK(core->sys_errors==1&&core->state==VCODEC_CORE_FAILED&&core->error==cases[i].error,cases[i].what);
		CHECK(core->hfi_ops->sys_init(core)==ESHUTDOWN,"no command is sent after a system error");
		CHECK(!hfi2_begin(pkt,sizeof(pkt),0,1)&&vcodec_hfi_send(core,pkt,sizeof(hfi2_header))==ESHUTDOWN,
			"the queues stay closed until a reset");
		vcodec_hfi_sys_error(core,EIO);
		CHECK(core->sys_errors==1&&core->error==cases[i].error,"the first system error is the one reported");
		stop(core,fw);
	}
}

static void idle_tests(void){
	vcodec_fakefw*fw;
	vcodec_core*core=start(&fw);
	uint32_t pkt[24];
	uint64_t before;
	unsigned irqs;
	if(!core){CHECK(false,"start a core for the idle checks");return;}
	CHECK(!core->hfi_ops->sys_init(core)&&!core->hfi_ops->sys_image_version(core),"boot");
	before=runs(core);
	irqs=vcodec_fakefw_get_stats(fw).irqs;
	msleep(200);
	CHECK(runs(core)==before&&vcodec_fakefw_get_stats(fw).irqs==irqs,"an idle core does not run its worker");
	if(hfi2_begin(pkt,sizeof(pkt),0,1)||
	   hfi2_append(pkt,sizeof(pkt),&(hfi2_packet){.type=HFI2_PROP_INTRA_FRAME_POWER_COLLAPSE,.payload_info=HFI2_PAYLOAD_U32},
		&(uint32_t){1},4))CHECK(false,"build a property without an answer");
	CHECK(!vcodec_hfi_send(core,pkt,((hfi2_header*)pkt)->size)&&runs(core)==before,"a command without an answer wakes nothing");
	vcodec_hfi_kick(core);
	CHECK(runs(core)==before+1,"a submitter's kick runs the worker once");
	vcodec_fakefw_irq(fw,VCODEC_IRQ_MSG);
	CHECK(runs(core)==before+2,"an interrupt runs the worker once");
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
	const hfi2_packet*pkt;
	size_t at=sizeof(hfi2_header);
	(void)inst;
	delivered++;
	if((pkt=hfi2_packet_at(msg,size,&at)))delivered_type=pkt->type;
}

static bool took(vcodec_fakefw*fw,unsigned index,uint32_t type,uint32_t port,uint32_t arg){
	const vcodec_fakefw_cmd*c=vcodec_fakefw_cmd_at(fw,index);
	return c&&c->session_id==0x5e55&&c->type==type&&c->port==port&&c->arg[0]==arg;
}

static void session_tests(void){
	static const vcodec_prop psc[]={VCODEC_PROP_RESOLUTION,VCODEC_PROP_CROP,VCODEC_PROP_BIT_DEPTH};
	const uint32_t res=1920U<<16|1088,crop[2]={0,8};
	vcodec_fakefw*fw;
	vcodec_core*core=start(&fw);
	vcodec_inst inst={.session_id=0x5e55,.codec="hevc",.direction=VCODEC_DECODE,.hfi_msg=record_msg};
	vcodec_hfi_buf b={.type=VCODEC_BUF_BITSTREAM,.index=2,.iova=0x80000000,.size=0x10000,.data_size=0x1234,.timestamp=33};
	const vcodec_hfi_ops*ops;
	uint8_t msg[64];
	unsigned at;
	if(!core){CHECK(false,"start a core for a session");return;}
	ops=core->hfi_ops;
	inst.core=core;
	CHECK(!ops->sys_init(core),"boot before the session");
	vcodec_hfi_attach(core,&inst);
	at=vcodec_fakefw_count(fw);
	delivered=0;
	CHECK(!ops->session_open(&inst),"a session opens");
	CHECK(took(fw,at,HFI2_CMD_OPEN,HFI2_PORT_NONE,0x5e55)&&
		took(fw,at+1,HFI2_PROP_CODEC,HFI2_PORT_NONE,HFI2_CODEC_DECODE_HEVC)&&
		took(fw,at+2,HFI2_PROP_DEC_DEFAULT_HEADER,HFI2_PORT_BITSTREAM,0),
		"open, then the codec, then the decoder's default header");
	vcodec_hfi_flush(core);
	CHECK(delivered==1&&delivered_type==HFI2_CMD_OPEN,"the session sees the answer to its open");
	at=vcodec_fakefw_count(fw);
	CHECK(!ops->session_set_prop(&inst,VCODEC_PORT_BITSTREAM,VCODEC_PROP_RESOLUTION,&res,1)&&
		!ops->session_set_prop(&inst,VCODEC_PORT_BITSTREAM,VCODEC_PROP_CROP,crop,2)&&
		took(fw,at,HFI2_PROP_BITSTREAM_RESOLUTION,HFI2_PORT_BITSTREAM,res)&&
		vcodec_fakefw_cmd_at(fw,at+1)->payload_info==HFI2_PAYLOAD_64_PACKED,"properties go out with their payload types");
	CHECK(ops->session_set_prop(&inst,VCODEC_PORT_BITSTREAM,VCODEC_PROP_CROP,crop,1)==EINVAL&&
		ops->session_set_prop(&inst,VCODEC_PORT_BITSTREAM,(vcodec_prop)99,&res,1)==EINVAL,
		"a property of the wrong width or unknown is refused");
	at=vcodec_fakefw_count(fw);
	CHECK(!ops->session_subscribe(&inst,VCODEC_PORT_BITSTREAM,true,psc,ARRAY_SIZE(psc))&&
		took(fw,at,HFI2_CMD_SUBSCRIBE_MODE,HFI2_PORT_BITSTREAM,HFI2_MODE_PORT_SETTINGS_CHANGE)&&
		vcodec_fakefw_cmd_at(fw,at)->arg[1]==HFI2_PROP_BITSTREAM_RESOLUTION,"a subscription is answered");
	CHECK(!ops->session_start(&inst,VCODEC_PORT_BITSTREAM),"the input port starts");
	at=vcodec_fakefw_count(fw);
	CHECK(!ops->session_queue(&inst,&b)&&took(fw,at,HFI2_CMD_BUFFER,HFI2_PORT_BITSTREAM,HFI2_BUFFER_BITSTREAM)&&
		vcodec_fakefw_cmd_at(fw,at)->flags==HFI2_HOST_INTR_REQUIRED,"a bitstream buffer is queued without waiting");
	b.type=VCODEC_BUF_DPB;
	CHECK(!ops->session_queue(&inst,&b)&&took(fw,at+1,HFI2_CMD_BUFFER,HFI2_PORT_RAW,HFI2_BUFFER_DPB),
		"a decoder's DPB buffer goes to the raw port");
	b.type=99;
	CHECK(ops->session_queue(&inst,&b)==EINVAL,"an unknown buffer kind is refused");
	delivered=0;
	CHECK(!ops->session_drain(&inst)&&took(fw,vcodec_fakefw_count(fw)-1,HFI2_CMD_DRAIN,HFI2_PORT_BITSTREAM,0),
		"a decoder drains its input port");
	vcodec_hfi_flush(core);
	CHECK(delivered==1&&delivered_type==HFI2_CMD_DRAIN,"the drain's answer reaches the session");
	vcodec_fakefw_expect(fw,HFI2_CMD_START,VCODEC_FAKEFW_REFUSE,1);
	CHECK(ops->session_start(&inst,VCODEC_PORT_RAW)==EIO,"a refused start is EIO");
	CHECK(!ops->session_resume(&inst,VCODEC_PORT_RAW)&&
		took(fw,vcodec_fakefw_count(fw)-1,HFI2_CMD_RESUME,HFI2_PORT_RAW,HFI2_CMD_SETTINGS_CHANGE),
		"the output port resumes after a settings change");
	CHECK(!ops->session_stop(&inst,VCODEC_PORT_BITSTREAM)&&!ops->session_close(&inst),"the session stops and closes");
	vcodec_hfi_detach(core,&inst);
	delivered=0;
	if(hfi2_begin(msg,sizeof(msg),0x5e55,1)||
	   hfi2_append(msg,sizeof(msg),&(hfi2_packet){.type=HFI2_INFO_DATA_CORRUPT,.flags=HFI2_FW_INFORMATION},NULL,0)||
	   vcodec_fakefw_push(fw,msg,((hfi2_header*)msg)->size,true))CHECK(false,"push an event");
	vcodec_hfi_flush(core);
	CHECK(!delivered&&core->hfi.stats.orphans==1&&!core->sys_errors,"a message after detach reaches nobody, and is no error");
	inst.codec="mpeg2";
	CHECK(ops->session_open(&inst)==EINVAL,"a codec gen2 has no id for is refused");
	CHECK(!vcodec_fakefw_get_stats(fw).bad_commands,"every session command passed the firmware's checks");
	stop(core,fw);
}

static int vcodec_core_selftest(void){
	passed=failed=0;
	boot_tests();
	timeout_tests();
	refuse_tests();
	sys_error_tests();
	idle_tests();
	debug_tests();
	session_tests();
	log_info("vcodec core: %u passed, %u failed",passed,failed);
	return failed?EIO:0;
}

REGISTER_DRIVER_SELFTEST(qcom_vcodec_core,"qcom-vcodec-core","Qualcomm video codec transport and core on a fake firmware",
	vcodec_core_selftest,SELFTEST_DEFAULT);
