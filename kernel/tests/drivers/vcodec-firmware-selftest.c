// SPDX-License-Identifier: GPL-2.0-only
/*
 * The core start state machine around firmware failures (design §4.3,
 * review item 3): a missing or bad image puts the core in FAILED with one
 * WARN, retries wait out a doubling backoff and stay silent, and a start
 * that finally works leaves FAILED with one more WARN.
 */
#define TAG "vcodec-fw-test"
#include<defines.h>
#include<stdbool.h>
#include<stddef.h>
#include<stdint.h>
#include<errno.h>
#include<string.h>
#include<kernel/core/log.h>
#include<kernel/tests/selftest.h>
#include"../../drivers/media/qcom/vcodec/vcodec-internal.h"

#define CHECK(cond,what) do{if(cond)passed++;else{failed++;log_error("FAIL: %s",what);}}while(0)
#define DEVICE_ID "vcodec-fw-test-dev"

typedef struct fw_fake{
	int load_error,boot_error,init_error;
	unsigned power_on,power_off,loads,unloads,opens,closes,boots,inits;
	unsigned warnings,missing,recovered;
	uint64_t now;
}fw_fake;

static unsigned passed,failed;
static fw_fake fake;

static int fake_power_on(vcodec_core*core){(void)core;fake.power_on++;return 0;}
static void fake_power_off(vcodec_core*core){(void)core;fake.power_off++;}
static int fake_load(vcodec_core*core){(void)core;fake.loads++;return fake.load_error;}
static void fake_unload(vcodec_core*core){(void)core;fake.unloads++;}
static int fake_open(vcodec_core*core){(void)core;fake.opens++;return 0;}
static void fake_close(vcodec_core*core){(void)core;fake.closes++;}
static int fake_boot(vcodec_core*core){(void)core;fake.boots++;return fake.boot_error;}
static int fake_init(vcodec_core*core){(void)core;fake.inits++;return fake.init_error;}
static uint64_t fake_now(void){return fake.now;}

/* The idle collapse (design §11) never comes during a test; a started core is stopped before it goes. */
static uint64_t hold_idle(vcodec_core*core,uint64_t ms){(void)core;(void)ms;return 3600000;}

static const vcodec_core_steps steps={
	.power_on=fake_power_on,
	.power_off=fake_power_off,
	.firmware_load=fake_load,
	.firmware_unload=fake_unload,
	.hfi_open=fake_open,
	.hfi_close=fake_close,
	.boot=fake_boot,
	.sys_init=fake_init,
	.now_ms=fake_now,
	.idle_delay=hold_idle,
};

static bool capture(log_level level,const char*str,size_t length,void*data){
	(void)length;(void)data;
	if(level!=LOG_WARNING||!strstr(str,DEVICE_ID))return true;
	fake.warnings++;
	if(strstr(str,"missing"))fake.missing++;
	if(strstr(str,"recovered"))fake.recovered++;
	return true;
}

static void setup(vcodec_core*core,device*dev){
	memzero(core,sizeof(*core));
	vcodec_core_init(core);
	memzero(dev,sizeof(*dev));
	strlcpy(dev->id,DEVICE_ID,sizeof(dev->id));
	core->dev=dev;
	core->soc=&vcodec_soc_sm8750;
	core->vpu=core->soc->vpu;
	core->hfi_ops=&vcodec_hfi_gen2_ops;
	core->platform.firmware="qcom/vpu/vpu35_p4.mbn";
	core->steps=&steps;
	memzero(&fake,sizeof(fake));
	fake.now=1000;
}

/* Retry once the backoff is over; returns the start result. */
static int retry(vcodec_core*core){
	fake.now=core->retry_at_ms;
	return vcodec_core_start(core);
}

static void missing_tests(void){
	static vcodec_core core;
	device dev;
	unsigned loads;
	setup(&core,&dev);
	fake.load_error=ENOENT;
	CHECK(vcodec_core_start(&core)==ENOENT&&core.state==VCODEC_CORE_FAILED&&core.error==ENOENT,
		"a missing image puts the core in FAILED with its errno");
	CHECK(fake.warnings==1&&fake.missing==1,"entering FAILED logs exactly one WARN naming the missing image");
	CHECK(fake.power_on==1&&fake.power_off==1&&!fake.unloads&&!fake.boots,"the failed start powers off again");
	loads=fake.loads;
	CHECK(vcodec_core_start(&core)==EAGAIN&&fake.loads==loads&&fake.power_on==1,
		"during the backoff a start returns EAGAIN without touching the hardware");
	fake.now=core.retry_at_ms-1;
	CHECK(vcodec_core_start(&core)==EAGAIN&&fake.loads==loads,"the backoff lasts its full second");
	CHECK(retry(&core)==ENOENT&&fake.loads==loads+1&&core.backoff_ms==2000,"after it the start retries, then waits twice as long");
	for(unsigned i=0;i<10;i++)(void)retry(&core);
	CHECK(core.backoff_ms==60000&&core.state==VCODEC_CORE_FAILED,"the backoff stops doubling at 60 s");
	CHECK(fake.warnings==1,"retries that still fail stay silent");
	fake.load_error=0;
	CHECK(!retry(&core)&&core.state==VCODEC_CORE_ON&&!core.error&&!core.backoff_ms&&fake.inits==1,
		"the image arriving brings the core up through HFI init");
	CHECK(fake.warnings==2&&fake.recovered==1,"leaving FAILED logs exactly one more WARN");
	CHECK(!vcodec_core_start(&core)&&fake.boots==1,"a started core starts once");
	vcodec_core_stop(&core);
	CHECK(core.state==VCODEC_CORE_OFF&&fake.unloads==1&&fake.closes==1,"stop closes HFI, unloads the image and powers off");
	CHECK(!vcodec_core_start(&core)&&fake.warnings==2,"a normal start logs no WARN");
	vcodec_core_stop(&core);
	vcodec_media_down(&core);
}

static void bad_image_tests(void){
	static vcodec_core core;
	device dev;
	setup(&core,&dev);
	fake.load_error=EINVAL;
	CHECK(vcodec_core_start(&core)==EINVAL&&core.state==VCODEC_CORE_FAILED&&fake.warnings==1&&!fake.missing,
		"a refused image fails with one WARN that is not about a missing file");
	fake.load_error=EPROBE_DEFER;
	CHECK(retry(&core)==EPROBE_DEFER&&core.state==VCODEC_CORE_FAILED&&fake.warnings==1,
		"storage that is not there yet keeps FAILED quietly");
	fake.load_error=0;
	CHECK(!retry(&core)&&fake.warnings==2&&fake.recovered==1,"a later good start recovers once");
	vcodec_core_stop(&core);
	vcodec_media_down(&core);
	setup(&core,&dev);
	fake.load_error=EPROBE_DEFER;
	CHECK(vcodec_core_start(&core)==EPROBE_DEFER&&core.state==VCODEC_CORE_OFF&&!fake.warnings,
		"a deferral from OFF is no failure");
	vcodec_media_down(&core);
}

static void boot_tests(void){
	static vcodec_core core;
	device dev;
	setup(&core,&dev);
	fake.boot_error=ETIMEDOUT;
	CHECK(vcodec_core_start(&core)==ETIMEDOUT&&core.state==VCODEC_CORE_FAILED&&fake.closes==1&&fake.unloads==1&&fake.power_off==1&&
		fake.warnings==1,"a VPU boot timeout unloads, powers off and fails once");
	setup(&core,&dev);
	fake.init_error=ETIMEDOUT;
	CHECK(vcodec_core_start(&core)==ETIMEDOUT&&fake.inits==1&&fake.closes==1&&fake.unloads==1&&
		core.state==VCODEC_CORE_FAILED,"an HFI init failure closes HFI and unwinds the firmware too");
	fake.init_error=0;
	CHECK(!retry(&core)&&core.state==VCODEC_CORE_ON&&fake.recovered==1,"with HFI init the core reaches ON");
	vcodec_core_fail(&core,EIO);
	CHECK(core.state==VCODEC_CORE_FAILED&&fake.warnings==3,"a later failure enters FAILED with one WARN again");
	vcodec_core_fail(&core,EIO);
	CHECK(fake.warnings==3,"failing again while FAILED is silent");
	vcodec_core_stop(&core);
	vcodec_media_down(&core);
}

/* Review I4: the SFR says its size, and the whole UC region the VPU is told is backed. */
static void shared_memory_tests(void){
	static const vcodec_soc*const socs[]={&vcodec_soc_sdm845,&vcodec_soc_sm8750};
	static uint32_t sfr[1024];
	for(size_t i=0;i<ARRAY_SIZE(socs);i++){
		size_t queues=0,bytes=vcodec_hfi_memory_size(socs[i],&queues);
		size_t extra=socs[i]->hfi==VCODEC_HFI_GEN1?4096U:0U;
		CHECK(bytes>=vcodec_uc_region_size(socs[i])&&queues+4096U+extra<=bytes,
			"the allocation spans the advertised UC region: queues, SFR and on Venus the QDSS area");
	}
	vcodec_sfr_init(sfr);
	CHECK(sfr[0]==4096U,"the SFR's first word is its size");
}

static int vcodec_firmware_selftest(void){
	log_backend*backend;
	passed=failed=0;
	if(!(backend=log_register_flush_cb_no_replay("vcodec-fw-test",LOG_INFO,capture,NULL))){
		log_error("FAIL: capture the log");
		return EIO;
	}
	missing_tests();
	bad_image_tests();
	boot_tests();
	shared_memory_tests();
	(void)log_unregister_flush_cb(backend);
	CHECK(vcodec_firmware_protect(NULL)==EINVAL,"no table, no content protection");
	log_info("vcodec firmware: %u passed, %u failed",passed,failed);
	return failed?EIO:0;
}

REGISTER_DRIVER_SELFTEST(qcom_vcodec_firmware,"qcom-vcodec-firmware","Qualcomm video codec firmware failure state",
	vcodec_firmware_selftest,SELFTEST_DEFAULT);
