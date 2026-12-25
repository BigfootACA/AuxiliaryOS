// SPDX-License-Identifier: GPL-2.0-only
/*
 * The core start end to end, both HFI generations: power on and the VPU
 * boot run the real register sequences on a fake register window, the HFI
 * transport and packet layers run against the fake firmware, which takes
 * the doorbell writes and answers through the interrupt status register.
 * start -> VPU boot -> HFI init -> SYS_INIT -> image version -> ON, then
 * the failures: missing firmware, SYS_INIT timeout, a system error and a
 * watchdog during the start, each with exactly one WARN; and the recovery
 * after a runtime system error (design §8): up again, or FAILED after the
 * third attempt.
 */
#define TAG "vcodec-start-test"
#include<defines.h>
#include<stdbool.h>
#include<stddef.h>
#include<stdint.h>
#include<errno.h>
#include<stdio.h>
#include<stdlib.h>
#include<string.h>
#include<kernel/core/log.h>
#include<kernel/ipc/ipcbus.h>
#include<kernel/media/core.h>
#include<kernel/tests/selftest.h>
#include"../../drivers/media/qcom/vcodec/fakefw.h"
#include"../../drivers/media/qcom/vcodec/hfi-gen1.h"
#include"../../drivers/media/qcom/vcodec/hfi-gen2.h"

#define CHECK(cond,what) do{if(cond)passed++;else{failed++;log_error("FAIL: %s: %s",g->name,what);}}while(0)
#define DEVICE_ID "vcodec-start-test-dev"

typedef struct gen{
	const char*name;
	const vcodec_soc*soc;
	uint32_t init,version;			/* the SYS_INIT and image version command types */
	uint32_t doorbell,ctrl_init,ctrl_status,intr_status;
	uint32_t msg_bit,wd_bit;
	uint32_t collapse;			/* the power collapse command */
	const char*version_cmd;			/* the image version command, as a system error line names it */
	uint32_t pc_status,pc_bit,wfi_reg,wfi_bit;	/* PC_READY and WFI, as the collapse polls them */
}gen;

static const gen gens[]={
	{"gen2",&vcodec_soc_sm8750,HFI2_CMD_INIT,HFI2_PROP_IMAGE_VERSION,0xa0150,0xa0048,0xa004c,0xb000c,BIT(2),BIT(3),
		HFI2_CMD_POWER_COLLAPSE,"IMAGE_VERSION",0xa004c,BIT(8),0xc0010,BIT(0)},
	{"gen1",&vcodec_soc_sdm845,HFI1_CMD_SYS_INIT,HFI1_CMD_SYS_GET_PROPERTY,0xdf018,0xd2048,0xd204c,0xe000c,0x4,0x10,
		HFI1_CMD_SYS_PC_PREP,"SYS_GET_PROPERTY",0xd204c,BIT(8),0xe2014,BIT(0)},
};

typedef struct start_fake{
	struct{
		uint32_t offset,value;
	}regs[64];
	unsigned nregs;
	const vcodec_vpu_ops*firmware;	/* the fake firmware's own ops: doorbell and interrupt status */
	int load_error;
	unsigned loads,unloads,doorbells;
	unsigned warnings,missing,sys_error_lines,recovered,ready;
	uint64_t now;
	vcodec_core_state state_at_load;	/* review I1: BOOTING before any side effect */
	unsigned quiesces;
	bool running_at_quiesce;		/* review I3: the interrupt goes while the transport still runs */
	unsigned frees;
	bool halted_at_free;			/* r2 item 4: the queue memory goes after unload and power off */
	unsigned failed_starts;			/* WARNs of a start that failed */
	uint64_t recover_ms[8];			/* the delays the recovery asked for */
	unsigned sfr_lines;			/* system error lines that carried the SFR text, cut at 128 bytes */
	uint64_t idle_ms;			/* the idle delay the core asked for */
	unsigned idle_asked;
	unsigned recover_asked;
	unsigned cmd_lines;			/* system error lines naming the unanswered command */
	unsigned collapse_lines;		/* system error lines naming the failed collapse */
	unsigned give_ups;			/* ERROR lines: crashed too often, given up */
	char events[256];			/* controller domain on/off, TrustZone resume/suspend, VPU boot, in order */
	size_t nev;
	uint32_t tz_id;				/* the id the last TrustZone call named */
	int resume_error,suspend_error;		/* what TrustZone answers */
	unsigned tz_warnings;			/* WARN lines: TrustZone refused */
	bool probe_suspend,probe_rang;		/* send a command inside the suspend call: what it got */
	int probed;
}start_fake;

static const gen*g;
static unsigned passed,failed;
static start_fake fake;
static vcodec_core*core;
static vcodec_fakefw*fw;
static device dev;

static uint32_t*reg(uint32_t offset){
	for(unsigned i=0;i<fake.nregs;i++)if(fake.regs[i].offset==offset)return &fake.regs[i].value;
	if(fake.nregs>=ARRAY_SIZE(fake.regs))return NULL;
	fake.regs[fake.nregs]=(typeof(fake.regs[0])){offset,0};
	return &fake.regs[fake.nregs++].value;
}

static uint32_t io_read(void*context,uint32_t offset){
	uint32_t*value,status,bits=0;
	(void)context;
	if(offset==g->intr_status){
		/* The fake firmware latches what it raised; the VPU reports it in its wrapper bits. */
		status=fake.firmware->irq_status(core);
		if(status&VCODEC_IRQ_MSG)bits|=g->msg_bit;
		if(status&VCODEC_IRQ_WATCHDOG)bits|=g->wd_bit;
		return bits;
	}
	/* A Venus codec GDSC stays on under software control: the wrapper reports it powered. */
	if(offset==0xe0090U||offset==0xe0110U)return BIT(1);
	value=reg(offset);
	return value?*value:0;
}

static void event(const char*what){
	int n=snprintf(fake.events+fake.nev,sizeof(fake.events)-fake.nev,"%s ",what);
	if(n>0&&fake.nev+(size_t)n<sizeof(fake.events))fake.nev+=(size_t)n;
}

static void events_reset(void){
	fake.nev=0;
	fake.events[0]=0;
}

static void io_write(void*context,uint32_t offset,uint32_t data){
	uint32_t*value=reg(offset);
	(void)context;
	if(value)*value=data;
	if(offset==g->ctrl_init&&data==1)event("boot");
	if(offset==g->doorbell){
		fake.doorbells++;
		fake.firmware->raise_doorbell(core);
	}
}

static void io_delay(void*context,unsigned microseconds){
	(void)context;(void)microseconds;
}

static int io_resource(void*context,vcodec_res_kind kind,const char*name,bool on){
	(void)context;
	if(kind==VCODEC_RES_DOMAIN&&!strcmp(name,"venus"))event(on?"on":"off");
	return 0;
}

static int fake_set_state(vcodec_core*c,bool resume,uint32_t id){
	if(!resume&&fake.probe_suspend){
		unsigned doorbells=fake.doorbells;
		fake.probed=c->hfi_ops->sys_image_version(c);
		fake.probe_rang=fake.doorbells!=doorbells;
	}
	fake.tz_id=id;
	event(resume?"resume":"suspend");
	return resume?fake.resume_error:fake.suspend_error;
}

static const vcodec_io io={
	.read=io_read,
	.write=io_write,
	.delay=io_delay,
	.resource=io_resource,
};

static int fake_load(vcodec_core*c){
	fake.state_at_load=c->state;
	fake.loads++;
	return fake.load_error;
}
static void fake_free(vcodec_core*c){
	if(!fake.frees++)fake.halted_at_free=!c->powered&&!c->hfi.running&&fake.unloads==fake.loads;
	vcodec_hfi_memory_put(c);
}
static void fake_quiesce(vcodec_core*c){
	if(!fake.quiesces++)fake.running_at_quiesce=c->hfi.running;
}
static void fake_unload(vcodec_core*c){(void)c;fake.unloads++;}
static uint64_t fake_now(void){return fake.now;}
/* The delay is recorded; the test runs the attempt itself. */
static uint64_t fake_recover_delay(vcodec_core*c,uint64_t ms){
	(void)c;
	if(fake.recover_asked<ARRAY_SIZE(fake.recover_ms))fake.recover_ms[fake.recover_asked]=ms;
	fake.recover_asked++;
	return 3600000;
}

/* Power, queues, VPU boot and HFI are the real ones; only the PAS boot is faked. */
static uint64_t fake_idle_delay(vcodec_core*c,uint64_t ms){
	(void)c;
	fake.idle_ms=ms;
	fake.idle_asked++;
	return 3600000;
}

static const vcodec_core_steps steps={
	.firmware_load=fake_load,
	.firmware_unload=fake_unload,
	.irq_quiesce=fake_quiesce,
	.hfi_free=fake_free,
	.now_ms=fake_now,
	.recover_delay=fake_recover_delay,
	.idle_delay=fake_idle_delay,
	.set_state=fake_set_state,
};

/* The reason the SFR tests wrote, masked: the short one whole, or the long one cut at 128 bytes. */
static bool sfr_line(const char*str,size_t length){
	const char*sfr=strstr(str,"; SFR: "),*end=str+length;
	size_t n;
	if(!sfr)return false;
	sfr+=7;
	if(end-sfr>=22&&!strncmp(sfr,"VPU fault at fw.c:42.\"",22))return true;
	for(n=0;sfr+n<end&&sfr[n]=='x';n++);
	return n==128&&(sfr+n==end||sfr[n]!='x');
}

static bool capture(log_level level,const char*str,size_t length,void*data){
	(void)data;
	if(!strstr(str,DEVICE_ID))return true;
	if(level==LOG_ERROR&&strstr(str,"giving up"))fake.give_ups++;
	if(level==LOG_INFO&&strstr(str,"ready"))fake.ready++;
	if(level!=LOG_WARNING)return true;
	fake.warnings++;
	if(strstr(str,"missing"))fake.missing++;
	if(strstr(str,"system error"))fake.sys_error_lines++;
	if(g&&strstr(str,"cmd=")&&strstr(str,g->version_cmd)&&strstr(str,"unanswered"))fake.cmd_lines++;
	if(strstr(str,"power collapse failed"))fake.collapse_lines++;
	if(strstr(str,"TrustZone"))fake.tz_warnings++;
	if(sfr_line(str,length))fake.sfr_lines++;
	if(strstr(str,"recovered"))fake.recovered++;
	if(strstr(str,"failed to start"))fake.failed_starts++;
	return true;
}

static bool open_core(void){
	static const uint32_t ready[][2]={
		{0xb0010,0xffffffffU},
		{0xa004c,1},{0xd204c,1},
		{0xe0004,1},{0xe0030,1},{0xb0060,1},
		{0xe200c,BIT(24)},
	};
	memzero(&fake,sizeof(fake));
	fake.now=1000;
	for(size_t i=0;i<ARRAY_SIZE(ready);i++)*reg(ready[i][0])=ready[i][1];
	if(!(core=calloc(1,sizeof(*core))))return false;
	vcodec_core_init(core);
	memzero(&dev,sizeof(dev));
	strlcpy(dev.id,DEVICE_ID,sizeof(dev.id));
	core->dev=&dev;
	core->soc=g->soc;
	core->platform.firmware=g->soc->firmware;
	if(!(fw=vcodec_fakefw_create(core))){
		free(core);
		return false;
	}
	/* The fake firmware brought queue memory and its ops; the real VPU sequences drive it. */
	fake.firmware=core->vpu;
	core->vpu=g->soc->vpu;
	core->io=&io;
	core->steps=&steps;
	core->hfi.timeout_ms=200;
	return true;
}

static void close_core(void){
	vcodec_core_stop(core);
	vcodec_media_down(core);
	vcodec_fakefw_destroy(fw);
	free(core);
	core=NULL;
}

static bool sent(uint32_t type){
	for(unsigned i=0;i<vcodec_fakefw_count(fw);i++){
		const vcodec_fakefw_cmd*c=vcodec_fakefw_cmd_at(fw,i);
		if(c&&c->type==type)return true;
	}
	return false;
}

static unsigned sent_count(uint32_t type){
	unsigned n=0;
	for(unsigned i=0;i<vcodec_fakefw_count(fw);i++){
		const vcodec_fakefw_cmd*c=vcodec_fakefw_cmd_at(fw,i);
		if(c&&c->type==type)n++;
	}
	return n;
}

static void ready_tests(void){
	if(!open_core()){
		CHECK(false,"set up the core and the fake firmware");
		return;
	}
	CHECK(!vcodec_core_start(core)&&core->state==VCODEC_CORE_ON,"the core starts and is ON");
	CHECK(fake.state_at_load==VCODEC_CORE_BOOTING,"it is BOOTING before the firmware loads");
	CHECK(core->powered&&fake.loads==1&&core->hfi.running,"powered, firmware loaded, transport running");
	CHECK(*reg(g->ctrl_init)==1&&fake.doorbells>=1,"the VPU boot wrote CTRL_INIT and the doorbell rang");
	CHECK(vcodec_fakefw_count(fw)&&vcodec_fakefw_cmd_at(fw,0)->type==g->init,"SYS_INIT is the first command");
	CHECK(sent(g->version)&&!strcmp(core->fw_version,VCODEC_FAKEFW_VERSION),"the image version is asked and stored");
	CHECK(!fake.warnings&&fake.ready==1&&!core->sys_errors,"one ready line, no WARN, no system error");
	CHECK(core->hfi.stats.irqs>=1&&core->hfi.stats.msgs>=2,"the answers came through the interrupt status");
	fake.quiesces=0;
	fake.frees=0;
	vcodec_core_stop(core);
	CHECK(core->state==VCODEC_CORE_OFF&&!core->hfi.running&&!core->powered&&fake.unloads==1,
		"stop closes the transport, unloads and powers off");
	CHECK(fake.frees==1&&fake.halted_at_free,"the queue memory goes only once the VPU is halted");
	CHECK(fake.quiesces&&fake.running_at_quiesce,"the interrupt is quiesced before the transport closes");
	CHECK(!vcodec_core_start(core)&&core->state==VCODEC_CORE_ON&&!fake.warnings,"a second start works the same");
	close_core();
}

static void missing_tests(void){
	unsigned commands;
	if(!open_core()){
		CHECK(false,"set up the core and the fake firmware");
		return;
	}
	fake.load_error=ENOENT;
	CHECK(vcodec_core_start(core)==ENOENT&&core->state==VCODEC_CORE_FAILED,"missing firmware fails the start");
	CHECK(fake.warnings==1&&fake.missing==1,"with one WARN naming the image");
	CHECK(!core->hfi.running&&!core->powered&&!vcodec_fakefw_count(fw),"nothing reached the transport, power is off");
	commands=vcodec_fakefw_count(fw);
	fake.now=core->retry_at_ms;
	CHECK(vcodec_core_start(core)==ENOENT&&fake.warnings==1&&vcodec_fakefw_count(fw)==commands,"the retry is silent");
	fake.load_error=0;
	fake.now=core->retry_at_ms;
	CHECK(!vcodec_core_start(core)&&core->state==VCODEC_CORE_ON&&fake.warnings==2&&fake.recovered==1,
		"the image arriving recovers with one more WARN");
	close_core();
}

static void timeout_tests(void){
	if(!open_core()){
		CHECK(false,"set up the core and the fake firmware");
		return;
	}
	core->hfi.timeout_ms=50;
	vcodec_fakefw_expect(fw,g->init,VCODEC_FAKEFW_DROP,1);
	CHECK(vcodec_core_start(core)==ETIMEDOUT&&core->state==VCODEC_CORE_FAILED,"an unanswered SYS_INIT fails the start");
	CHECK(fake.warnings==1&&!fake.sys_error_lines&&!core->sys_errors,"one WARN; a timeout is no system error");
	CHECK(!core->hfi.running&&!core->powered&&fake.unloads==1,"the transport closed, firmware unloaded, power off");
	CHECK(fake.frees==1&&fake.halted_at_free,"a start that unwinds frees the queue memory after the halt too");
	fake.now=core->retry_at_ms;
	CHECK(!vcodec_core_start(core)&&core->state==VCODEC_CORE_ON&&fake.recovered==1&&fake.warnings==2,
		"the next start is answered and recovers");
	close_core();
}

static void sys_error_tests(vcodec_fakefw_action action,int error,const char*what){
	if(!open_core()){
		CHECK(false,"set up the core and the fake firmware");
		return;
	}
	vcodec_fakefw_expect(fw,g->init,action,1);
	CHECK(vcodec_core_start(core)==ESHUTDOWN&&core->state==VCODEC_CORE_FAILED&&core->error==error,what);
	CHECK(core->sys_errors==1&&fake.warnings==1&&fake.sys_error_lines==1,
		"one system error, one WARN for it, none for the failed start");
	CHECK(!core->hfi.running&&!core->powered&&fake.unloads==1,"the start unwinds after the system error");
	fake.now=core->retry_at_ms;
	CHECK(!vcodec_core_start(core)&&core->state==VCODEC_CORE_ON&&fake.warnings==2&&fake.recovered==1,
		"a later start brings the transport back and recovers once");
	/* Review I2: a runtime system error takes the core down before the recovery. */
	fake.quiesces=0;
	fake.frees=0;
	vcodec_core_sys_error(core,EIO);
	CHECK(core->state==VCODEC_CORE_RECOVERING,"a system error while ON stops the core");
	CHECK(vcodec_core_start(core)==EAGAIN,"no start while it goes down");
	flush_work(&core->fail_work);
	CHECK(core->state==VCODEC_CORE_RECOVERING&&fake.warnings==3&&fake.sys_error_lines==2,
		"then it is RECOVERING, with one WARN");
	CHECK(!core->hfi.running&&!core->powered&&fake.unloads==2&&fake.quiesces&&fake.running_at_quiesce,
		"interrupt, transport, firmware and power all went down, the interrupt first");
	CHECK(fake.frees==1&&fake.halted_at_free,"and the queue memory after the halt");
	CHECK(vcodec_core_start(core)==EAGAIN,"no start while it recovers");
	flush_delayed_work(&core->recover_work);
	CHECK(core->state==VCODEC_CORE_ON&&fake.recovered==2&&core->hfi.running&&fake.loads==3,
		"the recovery boots it again");
	vcodec_core_stop(core);
	CHECK(core->state==VCODEC_CORE_OFF&&!core->hfi.running&&!core->powered&&fake.unloads==3,
		"and a stop (remove) leaves nothing running");
	close_core();
}

/* The media device's State: its power and error. */
static bool media_state(const char*power,int64_t error){
	static uint8_t value[256];
	char path[64];
	size_t length=0;
	ipcbus_view view;
	const char*p;
	int64_t e=1;
	snprintf(path,sizeof(path),"/kernel/media/%s",core->media_name);
	if(ipcbus_kproperty_get(path,"State",value,sizeof(value),&length,NULL))return false;
	view=ipcbus_view_root(value,length,NULL);
	p=ipcbus_view_string(ipcbus_view_get(view,"power"),NULL);
	return p&&!strcmp(p,power)&&ipcbus_view_int(ipcbus_view_get(view,"error"),&e)&&e==error;
}

/* The media device events queued now, their types as a comma list. */
static void media_events(ipcbus_kconn*conn,char*out,size_t cap){
	struct ipcbus_recv_ent entries[8];
	uint32_t handles[8];
	size_t count=0,released=0;
	out[0]=0;
	if(!conn||ipcbus_kconn_recv(conn,NULL,0,entries,ARRAY_SIZE(entries),100,&count))return;
	for(size_t i=0;i<count;i++){
		const char*type=ipcbus_view_string(ipcbus_view_get(ipcbus_kconn_value(conn,&entries[i]),"type"),NULL);
		if(entries[i].handle)handles[released++]=entries[i].handle;
		if(!type)continue;
		if(out[0])strlcat(out,",",cap);
		strlcat(out,type,cap);
	}
	if(released)ipcbus_kconn_recv(conn,handles,released,NULL,0,0,&released);
}

extern void(*vcodec_test_up_hook)(vcodec_core*core);

/* After a bring-up, before the media device hears of it: the firmware crashes again. */
static void crash_after_up(vcodec_core*c){
	vcodec_test_up_hook=NULL;
	vcodec_hfi_sys_error(c,EIO);
}

/* Review G1-1: a crash after a bring-up but before its publication leaves the media device recovering. */
static void stale_up_tests(void){
	ipcbus_kconn*conn=NULL;
	ipcbus_ksub*sub=NULL;
	char path[64],events[128];
	if(!open_core()){
		CHECK(false,"set up the core and the fake firmware");
		return;
	}
	/* The first start: the crash comes before the media device is registered. */
	vcodec_test_up_hook=crash_after_up;
	CHECK(!vcodec_core_start(core)&&core->state==VCODEC_CORE_RECOVERING&&core->media,"the core crashed right after its start");
	vcodec_test_up_hook=NULL;
	CHECK(media_state("recovering",-EIO),"the new media device is registered recovering, not on");
	snprintf(path,sizeof(path),"/kernel/media/%s",core->media_name);
	CHECK(!ipcbus_kconn_create(0,&conn)&&!ipcbus_kconn_subscribe(conn,path,"Events",4,&sub),"subscribe to the device events");
	flush_work(&core->fail_work);
	flush_delayed_work(&core->recover_work);
	media_events(conn,events,sizeof(events));
	CHECK(core->state==VCODEC_CORE_ON&&media_state("on",0)&&!strcmp(events,"Recovered"),"its recovery posts Recovered");
	/* A recovery: the crash comes after its bring-up, before it publishes on. */
	vcodec_core_sys_error(core,ETIMEDOUT);
	flush_work(&core->fail_work);
	media_events(conn,events,sizeof(events));
	CHECK(!strcmp(events,"FirmwareCrashed"),"a crash");
	vcodec_test_up_hook=crash_after_up;
	flush_delayed_work(&core->recover_work);
	vcodec_test_up_hook=NULL;
	media_events(conn,events,sizeof(events));
	CHECK(core->state==VCODEC_CORE_RECOVERING&&media_state("recovering",-EIO)&&!strcmp(events,"FirmwareCrashed"),
		"a crash during the recovery's publication: recovering with the newer error, no stale Recovered");
	flush_work(&core->fail_work);
	flush_delayed_work(&core->recover_work);
	media_events(conn,events,sizeof(events));
	CHECK(core->state==VCODEC_CORE_ON&&media_state("on",0)&&!strcmp(events,"Recovered"),"then the real recovery posts Recovered");
	if(sub)ipcbus_ksub_destroy(sub);
	if(conn)ipcbus_kconn_destroy(conn);
	close_core();
}

/* Design §8: after a runtime system error the core comes back by itself, or is FAILED after three attempts. */
static void recovery_tests(void){
	ipcbus_kconn*conn=NULL;
	ipcbus_ksub*sub=NULL;
	char path[64],events[128];
	unsigned commands;
	if(!open_core()){
		CHECK(false,"set up the core and the fake firmware");
		return;
	}
	CHECK(!vcodec_core_start(core)&&core->state==VCODEC_CORE_ON,"the core starts");
	snprintf(path,sizeof(path),"/kernel/media/%s",core->media_name);
	CHECK(!ipcbus_kconn_create(0,&conn)&&!ipcbus_kconn_subscribe(conn,path,"Events",3,&sub),"subscribe to the device events");
	CHECK(media_state("on",0),"the media device is on");
	vcodec_core_sys_error(core,EIO);
	media_events(conn,events,sizeof(events));
	CHECK(media_state("recovering",-EIO)&&!strcmp(events,"FirmwareCrashed"),
		"a system error makes the media device recovering and posts FirmwareCrashed");
	flush_work(&core->fail_work);
	CHECK(core->state==VCODEC_CORE_RECOVERING&&!core->powered&&fake.unloads==1&&fake.recover_asked==1&&fake.recover_ms[0]==10,
		"down after the system error, the first attempt asked for in 10 ms");
	flush_delayed_work(&core->recover_work);
	CHECK(core->state==VCODEC_CORE_ON&&core->hfi.running&&fake.loads==2&&fake.recovered==1&&fake.recover_asked==1,
		"it is up again by itself, with one WARN");
	media_events(conn,events,sizeof(events));
	CHECK(media_state("on",0)&&!strcmp(events,"Recovered"),"the media device is on again and posts Recovered");
	CHECK(!vcodec_core_start(core)&&fake.loads==2,"a session's start finds it ON");
	/* Every attempt fails: 10 ms, 100 ms, 1 s, then FAILED. */
	fake.recover_asked=0;
	vcodec_core_sys_error(core,ETIMEDOUT);
	flush_work(&core->fail_work);
	fake.load_error=EIO;
	flush_delayed_work(&core->recover_work);
	CHECK(core->state==VCODEC_CORE_RECOVERING&&core->recover_tries==1&&fake.recover_asked==2&&fake.recover_ms[1]==100,
		"a failed attempt tries again in 100 ms");
	flush_delayed_work(&core->recover_work);
	CHECK(core->state==VCODEC_CORE_RECOVERING&&fake.recover_asked==3&&fake.recover_ms[2]==1000,"then in 1 s");
	media_events(conn,events,sizeof(events));
	CHECK(media_state("recovering",-ETIMEDOUT)&&!strcmp(events,"FirmwareCrashed"),"recovering all through the attempts");
	CHECK(!fake.failed_starts&&!core->powered&&!core->hfi.running,"silently, and down between");
	flush_delayed_work(&core->recover_work);
	CHECK(core->state==VCODEC_CORE_FAILED&&core->error==EIO&&fake.recover_asked==3&&fake.failed_starts==1,
		"the third failure is FAILED with its error, one WARN, no fourth attempt");
	media_events(conn,events,sizeof(events));
	CHECK(media_state("failed",-EIO)&&!events[0],"the media device is failed with that error");
	commands=vcodec_fakefw_count(fw);
	CHECK(vcodec_core_start(core)==EAGAIN&&fake.loads==5&&vcodec_fakefw_count(fw)==commands,
		"a session's start waits out the backoff, touching nothing");
	fake.load_error=0;
	fake.now=core->retry_at_ms;
	CHECK(!vcodec_core_start(core)&&core->state==VCODEC_CORE_ON&&fake.recovered==2,"after it the start recovers the core");
	media_events(conn,events,sizeof(events));
	CHECK(media_state("on",0)&&!strcmp(events,"Recovered"),"and the media device, Recovered");
	if(sub)ipcbus_ksub_destroy(sub);
	if(conn)ipcbus_kconn_destroy(conn);
	/* A stop while it recovers: nothing comes back after it. */
	vcodec_core_sys_error(core,EIO);
	flush_work(&core->fail_work);
	vcodec_core_stop(core);
	flush_delayed_work(&core->recover_work);
	CHECK(core->state==VCODEC_CORE_OFF&&!core->powered&&fake.loads==6,"a stop while it recovers cancels the recovery");
	close_core();
}

/* Design §8: the system error line carries the start of the firmware's SFR text. */
static void sfr_tests(void){
	char*text;
	if(!open_core()){
		CHECK(false,"set up the core and the fake firmware");
		return;
	}
	if(vcodec_core_start(core)||!core->sfr_mem){
		CHECK(false,"the core starts with an SFR");
		close_core();
		return;
	}
	text=(char*)core->sfr_mem+sizeof(uint32_t);
	strcpy(text,"VPU fault at fw.c:42\x01\"");
	vcodec_core_sys_error(core,EIO);
	flush_work(&core->fail_work);
	CHECK(fake.sys_error_lines==1&&fake.sfr_lines==1,"the WARN names the firmware's reason, control bytes masked");
	flush_delayed_work(&core->recover_work);
	text=(char*)core->sfr_mem+sizeof(uint32_t);
	memset(text,'x',300);
	text[300]=0;
	vcodec_core_sys_error(core,EIO);
	flush_work(&core->fail_work);
	CHECK(fake.sys_error_lines==2&&fake.sfr_lines==2,"a long reason is cut at 128 bytes");
	close_core();
}

extern void(*vcodec_test_collapse_hook)(vcodec_core*core);

/* In the collapse, the VPU ready for it: the firmware fails now. */
static void error_in_collapse(vcodec_core*c){
	vcodec_test_collapse_hook=NULL;
	vcodec_hfi_sys_error(c,EIO);
}

/* Design §11: idle, the VPU is collapsed and powered off; a session wakes it without reloading the firmware. */
static void collapse_tests(void){
	unsigned doorbells;
	bool held=false;
	if(!open_core()){
		CHECK(false,"set up the core and the fake firmware");
		return;
	}
	*reg(g->pc_status)|=g->pc_bit;
	*reg(g->wfi_reg)|=g->wfi_bit;
	CHECK(!vcodec_core_start(core)&&core->state==VCODEC_CORE_ON&&fake.idle_asked==1&&fake.idle_ms==2000,
		"up with no session holding it, a collapse is due in 2 s");
	flush_delayed_work(&core->collapse_work);
	CHECK(core->state==VCODEC_CORE_COLLAPSED&&!core->powered&&core->hfi.collapsed&&sent_count(g->collapse)==1,
		"idle, the collapse command goes out and the VPU powers off");
	CHECK(fake.loads==1&&!fake.unloads&&core->hfi.running,"the firmware stays loaded, the transport set up");
	doorbells=fake.doorbells;
	CHECK(core->hfi_ops->sys_image_version(core)==EAGAIN&&fake.doorbells==doorbells,"nothing is sent to a collapsed VPU");
	*reg(g->ctrl_init)=0;
	CHECK(!vcodec_core_use(core,&held)&&held&&core->state==VCODEC_CORE_ON&&core->powered&&!core->hfi.collapsed,
		"a session's hold wakes it");
	CHECK(*reg(g->ctrl_init)==1&&fake.loads==1&&sent_count(g->init)==1,"with the boot registers, no reload, no SYS_INIT");
	CHECK(!core->hfi_ops->sys_image_version(core)&&fake.doorbells>doorbells,"and the firmware answers again");
	flush_delayed_work(&core->collapse_work);
	CHECK(core->state==VCODEC_CORE_ON&&core->powered,"a held core does not collapse");
	vcodec_core_release(core,&held);
	CHECK(!held&&fake.idle_asked>=2,"the last release starts the idle time again");
	flush_delayed_work(&core->collapse_work);
	CHECK(core->state==VCODEC_CORE_COLLAPSED&&sent_count(g->collapse)==2,"then it collapses again");
	/* A VPU that never says it is ready to collapse: a system error, then the recovery. */
	CHECK(!vcodec_core_use(core,&held)&&core->state==VCODEC_CORE_ON,"woken once more");
	vcodec_core_release(core,&held);
	*reg(g->pc_status)&=~g->pc_bit;
	*reg(g->wfi_reg)&=~g->wfi_bit;
	flush_delayed_work(&core->collapse_work);
	CHECK(core->sys_errors==1&&core->state==VCODEC_CORE_RECOVERING&&!core->hfi.collapsed,
		"a collapse that fails is a system error");
	flush_work(&core->fail_work);
	CHECK(fake.collapse_lines==1,"its line says the power collapse failed");
	flush_delayed_work(&core->recover_work);
	CHECK(core->state==VCODEC_CORE_ON&&fake.recovered==1&&fake.loads==2,"and the core recovers");
	/* Review F r2 R2-2: a system error that lands in the collapse is not overwritten by it. */
	*reg(g->pc_status)|=g->pc_bit;
	*reg(g->wfi_reg)|=g->wfi_bit;
	vcodec_test_collapse_hook=error_in_collapse;
	flush_delayed_work(&core->collapse_work);
	vcodec_test_collapse_hook=NULL;
	CHECK(core->sys_errors==2&&core->state==VCODEC_CORE_RECOVERING&&!core->hfi.collapsed,
		"a system error during the collapse leaves the core recovering, not collapsed");
	flush_work(&core->fail_work);
	flush_delayed_work(&core->recover_work);
	CHECK(core->state==VCODEC_CORE_ON&&fake.recovered==2&&fake.loads==3&&core->hfi.running,"and the recovery brings it back");
	close_core();
}

extern void(*vcodec_test_timeout_hook)(vcodec_core*core,vcodec_hfi_wait*w);

/* As the call gives up, the answer arrives: the worker takes the waiter first. */
static void answer_at_timeout(vcodec_core*c,vcodec_hfi_wait*w){
	vcodec_hfi_resp resp={.session_id=w->session_id,.type=w->type,.port=w->port,.packet_id=w->packet_id};
	vcodec_test_timeout_hook=NULL;
	(void)vcodec_hfi_complete(c,&resp);
}

/* Design §7.2: three commands in a row unanswered are a system error; an answer in between resets the count. */
static void timeout_escalation_tests(void){
	if(!open_core()){
		CHECK(false,"set up the core and the fake firmware");
		return;
	}
	CHECK(!vcodec_core_start(core)&&core->state==VCODEC_CORE_ON,"the core starts");
	core->hfi.timeout_ms=20;
	vcodec_fakefw_expect(fw,g->version,VCODEC_FAKEFW_DROP,2);
	CHECK(core->hfi_ops->sys_image_version(core)==ETIMEDOUT&&core->hfi_ops->sys_image_version(core)==ETIMEDOUT,
		"two commands go unanswered");
	CHECK(!core->sys_errors&&core->state==VCODEC_CORE_ON,"two timeouts are not yet a system error");
	CHECK(!core->hfi_ops->sys_image_version(core),"an answered command");
	vcodec_fakefw_expect(fw,g->version,VCODEC_FAKEFW_DROP,3);
	CHECK(core->hfi_ops->sys_image_version(core)==ETIMEDOUT&&core->hfi_ops->sys_image_version(core)==ETIMEDOUT&&
		!core->sys_errors,"resets the count: two more are still none");
	CHECK(core->hfi_ops->sys_image_version(core)==ETIMEDOUT&&core->sys_errors==1&&core->state==VCODEC_CORE_RECOVERING,
		"the third in a row is a system error, and the core recovers");
	flush_work(&core->fail_work);
	CHECK(fake.cmd_lines==1,"its line names the command that went unanswered");
	flush_delayed_work(&core->recover_work);
	CHECK(core->state==VCODEC_CORE_ON&&fake.recovered==1,"up again");
	/* Review G2-1: an answer that lands as the call gives up still ends the run. */
	core->hfi.timeout_ms=20;
	vcodec_fakefw_expect(fw,g->version,VCODEC_FAKEFW_DROP,4);
	CHECK(core->hfi_ops->sys_image_version(core)==ETIMEDOUT&&core->hfi_ops->sys_image_version(core)==ETIMEDOUT,
		"two more go unanswered");
	vcodec_test_timeout_hook=answer_at_timeout;
	(void)core->hfi_ops->sys_image_version(core);
	vcodec_test_timeout_hook=NULL;
	CHECK(!core->hfi.timeouts_in_row,"one answered as its caller gave up resets the count");
	CHECK(core->hfi_ops->sys_image_version(core)==ETIMEDOUT&&core->sys_errors==1&&core->state==VCODEC_CORE_ON,
		"so the next timeout is the first again, no system error");
	/* Review G2-2: the collapse command's timeout is not counted; the collapse's failure is the one system error. */
	vcodec_fakefw_expect(fw,g->version,VCODEC_FAKEFW_DROP,1);
	CHECK(core->hfi_ops->sys_image_version(core)==ETIMEDOUT&&core->hfi.timeouts_in_row==2,"two in a row");
	*reg(g->pc_status)|=g->pc_bit;
	*reg(g->wfi_reg)|=g->wfi_bit;
	vcodec_fakefw_expect(fw,g->collapse,VCODEC_FAKEFW_DROP,1);
	flush_delayed_work(&core->collapse_work);
	/* Venus 3xx/4xx and Iris signal readiness in registers (Linux venus_suspend_3xx, iris_vpu_prepare_pc). */
	CHECK(core->hfi.timeouts_in_row==2&&core->sys_errors==1&&core->state==VCODEC_CORE_COLLAPSED,
		"no answer to the collapse command is waited for: collapsed, the count untouched");
	close_core();
}

/*
 * A firmware that crashes again soon after every recovery: three crashes
 * in a row recover, the fourth leaves the core FAILED for good with one
 * ERROR line and no WARN, and nothing starts it again. Crashes a minute
 * after the last start each begin a new run.
 */
static void crash_cap_tests(void){
	unsigned loads,warnings;
	bool held=false;
	if(!open_core()){
		CHECK(false,"set up the core and the fake firmware");
		return;
	}
	CHECK(!vcodec_core_start(core)&&core->state==VCODEC_CORE_ON,"the core starts");
	fake.now+=60000;
	for(unsigned i=0;i<3;i++){
		vcodec_core_sys_error(core,ETIMEDOUT);
		flush_work(&core->fail_work);
		flush_delayed_work(&core->recover_work);
		fake.now+=3500;
	}
	CHECK(core->state==VCODEC_CORE_ON&&fake.recovered==3&&!fake.give_ups,"three crashes in a row recover");
	loads=fake.loads;
	warnings=fake.warnings;
	vcodec_core_sys_error(core,ETIMEDOUT);
	flush_work(&core->fail_work);
	flush_delayed_work(&core->recover_work);
	CHECK(core->state==VCODEC_CORE_FAILED&&core->error==ETIMEDOUT&&fake.loads==loads&&!core->powered&&
		!core->hfi.running&&fake.unloads==fake.loads,"the fourth is given up: down and FAILED, no recovery");
	CHECK(fake.give_ups==1&&fake.warnings==warnings,"with one ERROR line and no WARN");
	fake.now+=3600000;
	CHECK(vcodec_core_use(core,&held)&&!held&&fake.loads==loads&&core->state==VCODEC_CORE_FAILED&&
		fake.give_ups==1&&fake.warnings==warnings,"a session later starts nothing and logs nothing");
	close_core();
	if(!open_core()){
		CHECK(false,"set up the core and the fake firmware");
		return;
	}
	CHECK(!vcodec_core_start(core),"the core starts again");
	for(unsigned i=0;i<5;i++){
		fake.now+=61000;
		vcodec_core_sys_error(core,ETIMEDOUT);
		flush_work(&core->fail_work);
		flush_delayed_work(&core->recover_work);
	}
	CHECK(core->state==VCODEC_CORE_ON&&fake.recovered==5&&!fake.give_ups,"crashes a minute apart always recover");
	close_core();
}

/*
 * TrustZone's state of the VPU, as Linux sets it: Venus (id 0) resumes
 * before every boot, the first included, a resume refused with EINVAL
 * being no error (venus_power_on, venus_set_hw_state); both generations
 * suspend after PC_READY before the power goes, and resume after power
 * on before the boot on a wake; Iris (its PAS id) only around a collapse
 * (iris_hfi_pm_suspend, iris_hfi_pm_resume).
 */
static void remote_state_tests(void){
	bool venus=g->soc->hfi==VCODEC_HFI_GEN1,held=false;
	uint32_t id=venus?0:g->soc->pas_id;
	if(!open_core()){
		CHECK(false,"set up the core and the fake firmware");
		return;
	}
	*reg(g->pc_status)|=g->pc_bit;
	*reg(g->wfi_reg)|=g->wfi_bit;
	CHECK(!vcodec_core_start(core)&&core->state==VCODEC_CORE_ON,"the core starts");
	CHECK(!strcmp(fake.events,venus?"on resume boot ":"on boot ")&&(!venus||!fake.tz_id),
		venus?"Venus: TrustZone resume (id 0) after power on, before the boot":"Iris: no TrustZone call at the first boot");
	events_reset();
	fake.tz_id=~0U;
	fake.probe_suspend=true;
	flush_delayed_work(&core->collapse_work);
	fake.probe_suspend=false;
	CHECK(core->state==VCODEC_CORE_COLLAPSED&&!strcmp(fake.events,"suspend off ")&&fake.tz_id==id,
		"the collapse suspends the VPU in TrustZone, then powers it off");
	CHECK(sent_count(g->collapse)==1&&fake.probed==EAGAIN&&!fake.probe_rang&&!core->hfi.suspending,
		"the collapse command went out; during the suspend nothing else is sent, no doorbell");
	events_reset();
	fake.tz_id=~0U;
	CHECK(!vcodec_core_use(core,&held)&&held&&core->state==VCODEC_CORE_ON&&!strcmp(fake.events,"on resume boot ")&&
		fake.tz_id==id,"the wake powers on, resumes the VPU in TrustZone, then boots it");
	vcodec_core_release(core,&held);
	CHECK(!fake.tz_warnings,"no WARN on the way");
	/* A suspend TrustZone refuses fails the collapse: a system error, the VPU not powered off. */
	events_reset();
	fake.suspend_error=EIO;
	flush_delayed_work(&core->collapse_work);
	CHECK(core->sys_errors==1&&core->state==VCODEC_CORE_RECOVERING&&!core->hfi.collapsed&&!core->hfi.suspending&&
		!strcmp(fake.events,"suspend "),"a refused suspend fails the collapse before the power goes, the transport reopened");
	CHECK(fake.tz_warnings==1,"with one WARN naming TrustZone");
	fake.suspend_error=0;
	flush_work(&core->fail_work);
	flush_delayed_work(&core->recover_work);
	CHECK(core->state==VCODEC_CORE_ON,"and the core recovers");
	close_core();
	/* Venus: a resume refused with EINVAL is no error (venus_set_hw_state); Iris has no such exception. */
	if(!open_core()){
		CHECK(false,"set up the core and the fake firmware");
		return;
	}
	fake.resume_error=EINVAL;
	if(venus)CHECK(!vcodec_core_start(core)&&core->state==VCODEC_CORE_ON&&!fake.tz_warnings,
		"Venus: a resume refused with EINVAL still boots, silently");
	else{
		*reg(g->pc_status)|=g->pc_bit;
		*reg(g->wfi_reg)|=g->wfi_bit;
		CHECK(!vcodec_core_start(core)&&core->state==VCODEC_CORE_ON,"Iris starts without TrustZone");
		flush_delayed_work(&core->collapse_work);
		CHECK(core->state==VCODEC_CORE_COLLAPSED,"and collapses");
		CHECK(vcodec_core_use(core,&held)&&!held&&core->sys_errors==1&&fake.tz_warnings==1,
			"Iris: a refused resume fails the wake with one WARN naming TrustZone");
	}
	close_core();
}

static int vcodec_start_selftest(void){
	log_backend*backend;
	passed=failed=0;
	if(!(backend=log_register_flush_cb_no_replay("vcodec-start-test",LOG_INFO,capture,NULL))){
		log_error("FAIL: capture the log");
		return EIO;
	}
	for(size_t i=0;i<ARRAY_SIZE(gens);i++){
		g=&gens[i];
		ready_tests();
		missing_tests();
		timeout_tests();
		sys_error_tests(VCODEC_FAKEFW_SYS_ERROR,EIO,"a system error packet during SYS_INIT fails the start");
		sys_error_tests(VCODEC_FAKEFW_WATCHDOG,ETIMEDOUT,"a watchdog during SYS_INIT fails the start");
		recovery_tests();
		stale_up_tests();
		sfr_tests();
		collapse_tests();
		timeout_escalation_tests();
		crash_cap_tests();
		remote_state_tests();
	}
	(void)log_unregister_flush_cb(backend);
	log_info("vcodec start: %u passed, %u failed",passed,failed);
	return failed?EIO:0;
}

REGISTER_DRIVER_SELFTEST(qcom_vcodec_start,"qcom-vcodec-start","Qualcomm video codec core start against the fake firmware",
	vcodec_start_selftest,SELFTEST_DEFAULT);
