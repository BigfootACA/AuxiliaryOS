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

static int vcodec_core_selftest(void){
	passed=failed=0;
	boot_tests();
	timeout_tests();
	refuse_tests();
	sys_error_tests();
	idle_tests();
	debug_tests();
	log_info("vcodec core: %u passed, %u failed",passed,failed);
	return failed?EIO:0;
}

REGISTER_DRIVER_SELFTEST(qcom_vcodec_core,"qcom-vcodec-core","Qualcomm video codec transport and core on a fake firmware",
	vcodec_core_selftest,SELFTEST_DEFAULT);
