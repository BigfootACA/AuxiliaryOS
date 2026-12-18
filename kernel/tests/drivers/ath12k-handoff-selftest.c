/* SPDX-License-Identifier: BSD-3-Clause-Clear */
#define TAG "ath12k-handoff-test"
#include<defines.h>
#include<errno.h>
#include<stdlib.h>
#include<string.h>
#include<kernel/core/log.h>
#include<kernel/tests/selftest.h>
#include<kernel/core/device-handoff.h>
#include<kernel/task/sync.h>
#include<kernel/task/task.h>
#include"../../drivers/net/wireless/ath/ath12k/pci.h"
#include"../../drivers/bus/mhi/host/internal.h"

/*
 * The handoff offline hook against a fake endpoint, from each state a
 * shutdown can start in: the MHI stop comes first (graceful only while the
 * firmware runs), then MSI release, bus master off, and the SoC reset that
 * leaves the chip in PBL with no SYS_ERR.
 */
/* BAD_EE: the SoC reset leaves AMSS once. RACE: .quiesce runs while the handoff
 * shuts the device down, and must wait, then refuse. QFAIL: a handoff arrives
 * while .quiesce shuts the device down and fails (BAD_EE); the handoff must
 * still find the device and take it offline. QRESTART: the handoff is
 * abandoned while .quiesce waits for the hook; online must not restart it. */
enum handoff_case{RUNNING,RDDM,FAILED,IDLE,BAD_EE,RACE,QFAIL,QRESTART};
enum hw_event{EV_MHI_RESET=1,EV_MASTER_OFF,EV_MSI_OFF,EV_SOC_RESET};

#define BHI 0x100U
#define BHIE 0x200U

struct handoff_test{
	struct ath12k_pci ar;
	device dev;
	pci_host_bridge host;
	pci_bus bus;
	pci_dev pci;
	uint8_t config[256];
	uint32_t regs[2048];
	struct{uint32_t off,value;}target[4];
	enum handoff_case mode;
	/* Hardware effects and shutdown steps, each in the order seen. */
	unsigned events[16],event_count,steps[8],step_count;
	unsigned resets_before_soc;
	bool soc_reset,bad_step,bad_ee;
	/* RACE: the quiesce started from inside the handoff's shutdown; QFAIL: the reverse. */
	completion raced;
	int race_result;
	unsigned restarts;
	bool race_started,race_early;
};

static struct handoff_test*active;
static unsigned checks;
#define CHECK(_expr) do{checks++;if(!(_expr)){log_error("case %u line %u: %s",t->mode,__LINE__,#_expr);r=EIO;goto out;}}while(0)

static uint16_t get16(const void*p){uint16_t v;memcpy(&v,p,2);return v;}
static void put32(void*p,uint32_t v){memcpy(p,&v,4);}

static void record(struct handoff_test*t,unsigned event){
	if(t->event_count<ARRAY_SIZE(t->events))t->events[t->event_count++]=event;
}

static int config_read(pci_host_bridge*host,uint8_t bus,uint8_t devfn,unsigned off,unsigned size,uint32_t*value){
	struct handoff_test*t=host->sysdata;
	if(bus||devfn||off+size>sizeof(t->config))return EINVAL;
	*value=0;
	memcpy(value,t->config+off,size);
	return 0;
}

static int config_write(pci_host_bridge*host,uint8_t bus,uint8_t devfn,unsigned off,unsigned size,uint32_t value){
	struct handoff_test*t=host->sysdata;
	if(bus||devfn||off+size>sizeof(t->config))return EINVAL;
	if(off==PCI_COMMAND&&(get16(t->config+PCI_COMMAND)&PCI_COMMAND_MASTER)&&!(value&PCI_COMMAND_MASTER))
		record(t,EV_MASTER_OFF);
	if(off==0x52&&(t->config[0x52]&1)&&!(value&1))record(t,EV_MSI_OFF);
	memcpy(t->config+off,&value,size);
	return 0;
}

static uint32_t*target_reg(struct handoff_test*t,uint32_t off){
	if(off&3)return NULL;
	if(off<sizeof(t->regs))return &t->regs[off/4];
	for(unsigned i=0;i<ARRAY_SIZE(t->target);i++)if(t->target[i].off==off)return &t->target[i].value;
	return NULL;
}

static int read_reg(mhi_controller*c,uint32_t off,uint32_t*value){
	uint32_t*reg=target_reg(c->priv,off);
	if(!reg)return ERANGE;
	*value=*reg;
	return 0;
}

static int write_reg(mhi_controller*c,uint32_t off,uint32_t value){
	struct handoff_test*t=c->priv;
	uint32_t*reg=target_reg(t,off);
	if(!reg)return ERANGE;
	*reg=value;
	if(off==0x3008&&(value&1)){
		/* The SoC global reset leaves PBL, with SYSERR until MHICTRL reset. */
		record(t,EV_SOC_RESET);
		t->soc_reset=true;
		t->regs[(BHI+BHI_EXECENV)/4]=t->bad_ee?MHI_EE_AMSS:MHI_EE_PBL;
		t->bad_ee=false;
		t->regs[MHISTATUS/4]=4;
	}
	return 0;
}

/* A crashed firmware never completes the MHI reset handshake. */
static int reset(mhi_controller*c){
	struct handoff_test*t=c->priv;
	if(!t->soc_reset)t->resets_before_soc++;
	if(t->regs[(BHI+BHI_EXECENV)/4]==MHI_EE_RDDM)return ETIMEDOUT;
	record(t,EV_MHI_RESET);
	t->regs[MHICTRL/4]=0;
	t->regs[MHISTATUS/4]=0;
	return pci_clear_master_checked(&t->pci);
}

static int racer(void*arg){
	struct handoff_test*t=arg;
	t->race_result=t->mode==QFAIL?device_handoff_take_offline():ath12k_pci_quiesce(&t->pci);
	complete_all(&t->raced);
	return 0;
}

/* Mid-shutdown, a removal begins; it must not run until the handoff is done. */
static void start_race(struct handoff_test*t){
	task*worker=task_create_kernel_ex("ath12k-handoff-race",racer,t,TASK_PRIORITY_DEFAULT,true);
	if(!worker||task_start(worker)){t->bad_step=true;return;}
	t->race_started=true;
	if(!wait_for_completion_timeout(&t->raced,50))t->race_early=true;
}

static void trace(struct ath12k_pci*ar,enum ath12k_pci_shutdown_step step){
	struct handoff_test*t=active;
	mhi_host*h=ar->mhi.host;
	if(!t||ar!=&t->ar)return;
	if(t->step_count<ARRAY_SIZE(t->steps))t->steps[t->step_count++]=step;
	switch(step){
		case ATH12K_PCI_SHUTDOWN_MHI_STOP:
			if((t->mode==RACE||t->mode==QFAIL)&&!t->race_started)start_race(t);
			break;
		case ATH12K_PCI_SHUTDOWN_ONLINE:
			if(t->mode==QRESTART&&!t->race_started)start_race(t);
			break;
		case ATH12K_PCI_SHUTDOWN_RESTART:
			/* As if the restart had brought the device back: the fake cannot. */
			t->restarts++;
			ar->down=false;
			break;
		case ATH12K_PCI_SHUTDOWN_IRQ_RELEASE:
			/* MHI has stopped: no context left, no DMA, bus mastering off. */
			if(h->started||h->prepared||dma_device_has_mappings(&t->dev)||
				(get16(t->config+PCI_COMMAND)&PCI_COMMAND_MASTER))t->bad_step=true;
			break;
		case ATH12K_PCI_SHUTDOWN_BUS_MASTER:
			if(t->pci.irq_mode||(t->config[0x52]&1)||h->started)t->bad_step=true;
			break;
		case ATH12K_PCI_SHUTDOWN_POWER_DOWN:
			if(t->pci.irq_mode||(t->config[0x52]&1)||h->started||
				(get16(t->config+PCI_COMMAND)&PCI_COMMAND_MASTER))t->bad_step=true;
			break;
		default:t->bad_step=true;
	}
}

static bool events_are(struct handoff_test*t,const unsigned*expected,unsigned count){
	if(t->event_count!=count)return false;
	for(unsigned i=0;i<count;i++)if(t->events[i]!=expected[i])return false;
	return true;
}

static int run_case(enum handoff_case mode){
	static const uint8_t image[]={1,2,3,4};
	static const mhi_channel_config channels[]={
		{.num=0,.name="IPCR",.num_elements=8,.dir=DMA_TO_DEVICE,.ee_mask=BIT(MHI_EE_AMSS)},
		{.num=1,.name="IPCR",.num_elements=8,.dir=DMA_FROM_DEVICE,.ee_mask=BIT(MHI_EE_AMSS)},
	};
	static const mhi_event_config events[]={{.num_elements=8}};
	static const mhi_controller_config config={.max_channels=2,.num_channels=2,.ch_cfg=channels,
		.num_events=1,.event_cfg=events};
	static const uint32_t offsets[]={0x1f80504,0x1f8060c,0x3008,0x1e081b0};
	struct handoff_test*t=zalloc(sizeof(*t));
	enum ath12k_pci_run_state expected=mode==RUNNING||mode==BAD_EE||mode==QFAIL||mode==QRESTART?ATH12K_PCI_RUNNING:
		mode==IDLE?ATH12K_PCI_IDLE:ATH12K_PCI_CRASHED;
	int r=ENOMEM,cleanup;
	if(!t)return r;
	t->mode=mode;
	t->bad_ee=mode==BAD_EE||mode==QFAIL;
	completion_init(&t->raced,"ath12k-handoff-race");
	strcpy(t->dev.id,"ath12k-handoff-test");
	t->host=(pci_host_bridge){.sysdata=t,.ops={.read=config_read,.write=config_write}};
	t->host.domain.host=&t->host;
	t->bus.domain=&t->host.domain;
	t->pci=(pci_dev){.bus=&t->bus,.dev=&t->dev,.pcie_cap=0x80,.msi_cap=0x50,.irq_mode=PCI_IRQ_MSI,.msi_vectors=1,
		.resource={{.assigned=true,.flags=PCI_RESOURCE_MEM,.size=sizeof(t->regs),.virt=t->regs}}};
	put32(t->config+PCI_COMMAND,(PCI_STATUS_CAP_LIST<<16)|PCI_COMMAND_MEMORY|PCI_COMMAND_MASTER);
	t->config[PCI_CAPABILITY_LIST]=0x50;
	put32(t->config+0x50,PCI_CAP_ID_MSI|(0x80<<8)|(1U<<16));
	put32(t->config+0x80,PCI_CAP_ID_EXP|(2<<16));
	/* Probe turned ASPM off; the power down gives the saved L0s/L1 back. */
	put32(t->config+0x90,(PCI_EXP_LNKSTA_DLLLA|0x23U)<<16);
	for(unsigned i=0;i<ARRAY_SIZE(offsets);i++)t->target[i].off=offsets[i];
	t->regs[BHIOFF/4]=BHI;
	t->regs[BHIEOFF/4]=BHIE;
	t->regs[MHICTRL/4]=0;
	t->ar=(struct ath12k_pci){.pdev=&t->pci,.bar=t->regs,.bar_size=sizeof(t->regs),.vectors=1,
		.hw=ath12k_hw_params_find(0x17cb,0x1107,2),.link_control=3,.aspm_saved=true};
	t->ar.mhi=(mhi_controller){.cntrl_dev=&t->dev,.reg_len=sizeof(t->regs),.iova_stop=UINT64_MAX,
		.read_reg=read_reg,.write_reg=write_reg,.reset=reset,.stop_dma=ath12k_pci_mhi_stop_dma,
		.priv=t,.fw_data=image,.fw_size=sizeof(image),.sbl_size=4,.seg_len=4,.rddm_size=8};
	mutex_init(&t->ar.reboot_lock,"ath12k-handoff-test");
	CHECK(t->ar.hw!=NULL);
	CHECK(!mhi_register_controller(&t->ar.mhi,&config));
	if(mode!=IDLE){
		/* Firmware download began: MHI owns contexts, RDDM buffers and the SBL. */
		CHECK(!mhi_prepare_for_power_up(&t->ar.mhi)&&!mhi_async_power_up(&t->ar.mhi));
		CHECK(t->ar.mhi.host->started&&dma_device_has_mappings(&t->dev));
		t->ar.started=true;
		t->ar.mhi.fw_data=NULL,t->ar.mhi.fw_size=0;
	}
	if(mode==RUNNING||mode==BAD_EE||mode==QFAIL||mode==QRESTART){
		t->regs[(BHI+BHI_EXECENV)/4]=MHI_EE_AMSS;
		t->regs[MHISTATUS/4]=MHI_STATE_M0<<8;
	}else if(mode==RDDM||mode==FAILED||mode==RACE){
		t->regs[(BHI+BHI_EXECENV)/4]=MHI_EE_RDDM;
		t->regs[MHISTATUS/4]=(MHI_STATE_SYS_ERR<<8)|4;
	}
	if(mode==FAILED){
		/* The startup failure path already retired MHI with bus mastering off. */
		CHECK(!mhi_power_down_forced(&t->ar.mhi)&&!t->resets_before_soc);
		CHECK(!(get16(t->config+PCI_COMMAND)&PCI_COMMAND_MASTER));
		t->ar.failed=true;
		t->event_count=0;
	}
	CHECK(ath12k_pci_run_state(&t->ar)==expected);
	CHECK(!ath12k_pci_handoff_attach(&t->ar)&&t->ar.handoff_registered);
	if(mode==RACE||mode==QFAIL||mode==QRESTART){
		pci_set_drvdata(&t->pci,&t->ar);
		CHECK(!ath12k_pci_reboot_attach(&t->ar)&&t->ar.reboot_registered);
	}
	active=t;
	ath12k_pci_shutdown_trace=trace;
	/* RACE goes through the handoff itself, which marks the hook offline. */
	r=mode==RACE||mode==QRESTART?device_handoff_take_offline():mode==QFAIL?ath12k_pci_quiesce(&t->pci):
		t->ar.handoff.offline(&t->ar.handoff);
	ath12k_pci_shutdown_trace=NULL;
	active=NULL;
	if(mode==QRESTART){
		/* Held offline, to be restarted if the handoff is abandoned. */
		CHECK(!r&&t->ar.down&&t->ar.handoff_resume&&t->ar.handoff.offlined);
		/* Abandoned while a removal waits for the hook: online starts .quiesce,
		 * which must find the device down, wait, and keep it down. */
		active=t;
		ath12k_pci_shutdown_trace=trace;
		device_handoff_bring_online();
		ath12k_pci_shutdown_trace=NULL;
		active=NULL;
		CHECK(t->race_started&&!t->race_early&&!wait_for_completion_timeout(&t->raced,2000));
		CHECK(!t->race_result&&t->ar.down&&!t->restarts&&!t->ar.failed&&!t->ar.quiescing);
		CHECK(!t->ar.handoff_registered&&!t->ar.reboot_registered&&!t->ar.handoff_resume);
		CHECK(!t->pci.irq_mode&&!(get16(t->config+PCI_COMMAND)&PCI_COMMAND_MASTER));
		r=0;
		goto out;
	}
	if(mode==QFAIL){
		/* The quiesce failed and kept both hooks; the handoff that waited for it
		 * shut the device down after all and holds it offline. */
		CHECK(r==EIO&&t->race_started&&!t->race_early&&!wait_for_completion_timeout(&t->raced,2000));
		CHECK(!t->race_result&&t->ar.down&&t->ar.handoff.offlined);
		CHECK(t->ar.handoff_registered&&t->ar.reboot_registered);
		CHECK(t->regs[(BHI+BHI_EXECENV)/4]==MHI_EE_PBL);
		unsigned resets=0;
		for(unsigned i=0;i<t->event_count;i++)resets+=t->events[i]==EV_SOC_RESET;
		CHECK(resets==2);
		CHECK(ath12k_pci_quiesce(&t->pci)==EBUSY&&t->ar.handoff_registered&&t->ar.reboot_registered);
		/* The test abandons the handoff without restarting the fake device. */
		t->ar.handoff_resume=false;
		device_handoff_bring_online();
		CHECK(!ath12k_pci_quiesce(&t->pci)&&!t->ar.handoff_registered&&!t->ar.reboot_registered);
		r=0;
		goto out;
	}
	if(mode==BAD_EE){
		/* Not PBL: no success claimed, no restart, and the next shutdown tries again. */
		CHECK(!r&&!t->ar.down&&!t->ar.handoff_resume&&t->ar.mmio_error==EIO&&t->ar.error_offset==0x48);
		CHECK(t->regs[(BHI+BHI_EXECENV)/4]==MHI_EE_AMSS);
		static const unsigned order[]={EV_MHI_RESET,EV_MASTER_OFF,EV_MSI_OFF,EV_SOC_RESET,EV_MHI_RESET};
		CHECK(events_are(t,order,ARRAY_SIZE(order)));
		t->event_count=0;
		CHECK(!t->ar.handoff.offline(&t->ar.handoff)&&t->ar.down&&t->ar.handoff_resume);
		t->ar.handoff_resume=false;
		static const unsigned again[]={EV_SOC_RESET,EV_MHI_RESET};
		CHECK(events_are(t,again,ARRAY_SIZE(again))&&t->regs[(BHI+BHI_EXECENV)/4]==MHI_EE_PBL);
		r=0;
		goto out;
	}
	if(mode==RACE){
		/* The removal waited out the handoff, then refused: the hook is held offline. */
		CHECK(!r&&t->race_started&&!t->race_early&&!wait_for_completion_timeout(&t->raced,2000));
		CHECK(t->race_result==EBUSY&&t->ar.handoff_registered&&t->ar.reboot_registered);
		device_handoff_bring_online();
		/* The handoff is abandoned: now quiesce may proceed, and leaves remove nothing to fail on. */
		unsigned before=t->event_count;
		CHECK(!ath12k_pci_quiesce(&t->pci)&&!t->ar.handoff_registered&&!t->ar.reboot_registered);
		CHECK(t->event_count==before);
	}
	CHECK(!r&&t->ar.down&&!t->bad_step);
	CHECK(t->ar.handoff_resume==(mode!=RDDM&&mode!=FAILED&&mode!=RACE));
	/* Nothing left to the next OS: no MHI, DMA, MSI or bus mastering. */
	CHECK(!t->ar.mhi.host->started&&!t->ar.mhi.host->prepared&&!dma_device_has_mappings(&t->dev));
	CHECK(!t->pci.irq_mode&&!(t->config[0x52]&1)&&!(get16(t->config+PCI_COMMAND)&PCI_COMMAND_MASTER));
	CHECK(get16(t->config+PCI_COMMAND)&PCI_COMMAND_MEMORY);
	if(mode==IDLE){
		/* As Linux before INIT_DONE: the chip itself is left as found. DMA
		 * ends before MHI memory is freed, so bus mastering goes first. */
		static const unsigned order[]={EV_MASTER_OFF,EV_MSI_OFF};
		CHECK(events_are(t,order,ARRAY_SIZE(order))&&!t->soc_reset&&!t->resets_before_soc);
		CHECK(t->step_count==3&&t->steps[0]==ATH12K_PCI_SHUTDOWN_MHI_STOP&&
			t->steps[1]==ATH12K_PCI_SHUTDOWN_IRQ_RELEASE&&t->steps[2]==ATH12K_PCI_SHUTDOWN_BUS_MASTER);
		CHECK(!(t->config[0x90]&3));
	}else{
		CHECK(t->step_count==4&&t->steps[0]==ATH12K_PCI_SHUTDOWN_MHI_STOP&&
			t->steps[1]==ATH12K_PCI_SHUTDOWN_IRQ_RELEASE&&t->steps[2]==ATH12K_PCI_SHUTDOWN_BUS_MASTER&&
			t->steps[3]==ATH12K_PCI_SHUTDOWN_POWER_DOWN);
		if(mode==RUNNING){
			/* Graceful: MHI reset ends DMA, and only then MSI and the SoC go. */
			static const unsigned order[]={EV_MHI_RESET,EV_MASTER_OFF,EV_MSI_OFF,EV_SOC_RESET,EV_MHI_RESET};
			CHECK(events_are(t,order,ARRAY_SIZE(order))&&t->resets_before_soc==1);
		}else if(mode==RDDM||mode==RACE){
			/* Forced: no MHI reset in RDDM; bus mastering off ends DMA instead. */
			static const unsigned order[]={EV_MASTER_OFF,EV_MSI_OFF,EV_SOC_RESET,EV_MHI_RESET};
			CHECK(events_are(t,order,ARRAY_SIZE(order))&&!t->resets_before_soc);
		}else{
			static const unsigned order[]={EV_MSI_OFF,EV_SOC_RESET,EV_MHI_RESET};
			CHECK(events_are(t,order,ARRAY_SIZE(order))&&!t->resets_before_soc);
		}
		/* PBL, SYS_ERR cleared and MHI out of reset: what the next driver starts from. */
		CHECK(t->regs[(BHI+BHI_EXECENV)/4]==MHI_EE_PBL&&!t->regs[MHISTATUS/4]&&!(t->regs[MHICTRL/4]&2));
		CHECK(!(*target_reg(t,0x3008)&1)&&!*target_reg(t,0x1f80504));
		CHECK((t->config[0x90]&3)==3);
	}
	/* An abandoned handoff restarts no crashed device; one held down cannot detach. */
	if(!t->ar.handoff_resume)CHECK(!t->ar.handoff.online(&t->ar.handoff)&&t->ar.down);
	t->ar.handoff_resume=false;
	/* A later reboot or remove finds the device already down. */
	t->event_count=0;
	if(mode!=RACE)CHECK(!t->ar.handoff.offline(&t->ar.handoff)&&!t->event_count);
	r=0;
out:
	ath12k_pci_shutdown_trace=NULL;
	active=NULL;
	if(t->race_started&&wait_for_completion_timeout(&t->raced,2000))return ETIMEDOUT;
	if(t->ar.reboot_registered&&(cleanup=ath12k_pci_reboot_detach(&t->ar))&&!r)r=cleanup;
	if(t->ar.handoff_registered&&(cleanup=ath12k_pci_handoff_detach(&t->ar))&&!r)r=cleanup;
	pci_set_drvdata(&t->pci,NULL);
	if(t->ar.mhi.host){
		t->regs[(BHI+BHI_EXECENV)/4]=MHI_EE_PBL;
		cleanup=mhi_unregister_controller(&t->ar.mhi);
		if(cleanup)return cleanup;
	}
	if(dma_device_has_mappings(&t->dev))return EBUSY;
	free(t);
	return r;
}

static int ath12k_handoff_selftest(void){
	int r;
	for(unsigned i=RUNNING;i<=QRESTART;i++)if((r=run_case(i)))return r;
	log_info("ath12k handoff self-test: %u checks passed",checks);
	return 0;
}

REGISTER_DRIVER_SELFTEST(ath12k_handoff,"ath12k-handoff","ath12k handoff shutdown ordering",
	ath12k_handoff_selftest,SELFTEST_DEFAULT);
