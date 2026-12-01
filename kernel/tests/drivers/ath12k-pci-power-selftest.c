/* SPDX-License-Identifier: BSD-3-Clause-Clear */
#define TAG "ath12k-power-test"
#include<defines.h>
#include<errno.h>
#include<stdlib.h>
#include<string.h>
#include<kernel/core/log.h>
#include<kernel/core/reboot.h>
#include<kernel/tests/selftest.h>
#include"../../drivers/net/wireless/ath/ath12k/pci.h"
#include"../../drivers/bus/mhi/host/internal.h"

enum power_mode{COLD,RESET_PENDING,SYSERR,WARM,ABSENT,ZERO_BHI,COMMAND_REFUSED,MSI_REFUSED,RESET_REFUSED,
	TARGET_COLD,TARGET_READ_REFUSED,TARGET_WARM_REFUSED,TARGET_WARM_REASSERTED,TARGET_RESET_READ_REFUSED};

struct power_test{
	struct ath12k_pci ar;
	device dev;
	pci_host_bridge host;
	pci_bus bus;
	pci_dev pci;
	uint8_t config[256];
	uint32_t regs[2048];
	struct{uint32_t off,value;}target[8];
	enum power_mode mode;
	unsigned resets,ctrl_reads,soc_resets;
	bool downloaded,bad_order,config_error,warm_written;
};

static unsigned checks;
#define CHECK(_expr) do{checks++;if(!(_expr)){log_error("line %u: %s",__LINE__,#_expr);r=EIO;goto out;}}while(0)

static uint16_t get16(const void*p){uint16_t v;memcpy(&v,p,2);return v;}
static void put32(void*p,uint32_t v){memcpy(p,&v,4);}

static int config_read(pci_host_bridge*host,uint8_t bus,uint8_t devfn,unsigned off,unsigned size,uint32_t*value){
	struct power_test*t=host->sysdata;
	if(t->config_error)return EIO;
	if(bus||devfn||off+size>sizeof(t->config))return EINVAL;
	*value=0;
	memcpy(value,t->config+off,size);
	return 0;
}

static int config_write(pci_host_bridge*host,uint8_t bus,uint8_t devfn,unsigned off,unsigned size,uint32_t value){
	struct power_test*t=host->sysdata;
	if(bus||devfn||off+size>sizeof(t->config))return EINVAL;
	if(t->mode==COMMAND_REFUSED&&off==PCI_COMMAND)value&=~PCI_COMMAND_MASTER;
	if(t->mode==MSI_REFUSED&&off==0x52)value&=~1U;
	memcpy(t->config+off,&value,size);
	return 0;
}

static uint32_t*target_reg(struct power_test*t,uint32_t off){
	if(off&3)return NULL;
	if(off<sizeof(t->regs))return &t->regs[off/4];
	for(unsigned i=0;i<ARRAY_SIZE(t->target);i++)if(t->target[i].off==off)return &t->target[i].value;
	return NULL;
}

static int read_reg(mhi_controller*c,uint32_t off,uint32_t*value){
	struct power_test*t=c->priv;
	uint32_t*reg=target_reg(t,off);
	if(!reg)return ERANGE;
	if(t->mode==TARGET_READ_REFUSED&&off==0x1e081b0)return EIO;
	if(t->mode==TARGET_RESET_READ_REFUSED&&off==0x3008&&t->soc_resets==1)return EIO;
	if(off==MHICTRL&&++t->ctrl_reads==2&&t->mode==RESET_PENDING)t->regs[off/4]=0;
	*value=*reg;
	return 0;
}

static int write_reg(mhi_controller*c,uint32_t off,uint32_t value){
	struct power_test*t=c->priv;
	uint32_t*reg=target_reg(t,off);
	if(!reg)return ERANGE;
	if(t->mode==TARGET_WARM_REFUSED&&off==0x1f80504)return EIO;
	*reg=value;
	if(off==0x1f80504){
		t->warm_written=true;
		if(t->mode==TARGET_WARM_REASSERTED)*reg=0x014c4e54;
	}
	if(off==0x3008){
		t->soc_resets++;
		if(!t->warm_written||*target_reg(t,0x1e08228)!=UINT32_MAX||
			(*target_reg(t,0x1f8031c)&4)||*target_reg(t,0x1e081b0)!=0x111||
			(t->ar.hw->pcie_hot_reset&&!(*target_reg(t,0x1e40304)&16))||t->regs[0x360/4]||t->regs[0x368/4]||
			t->regs[0x394/4]||t->regs[0x39c/4])t->bad_order=true;
	}
	if(off==0x100+BHI_IMGTXDB){
		t->downloaded=true;
		if((get16(t->config+PCI_COMMAND)&6)!=6||!(get16(t->config+0x52)&1)||
			(get16(t->config+0x90)&3)||t->regs[(0x100+BHI_INTVEC)/4])t->bad_order=true;
		t->regs[(0x100+BHI_STATUS)/4]=2U<<30;
		t->regs[(0x100+BHI_EXECENV)/4]=MHI_EE_SBL;
	}
	return 0;
}

static int reset(mhi_controller*c){
	struct power_test*t=c->priv;
	t->resets++;
	if(t->mode>=TARGET_COLD&&t->soc_resets!=2)t->bad_order=true;
	if(t->mode==RESET_REFUSED)return EBUSY;
	t->regs[MHICTRL/4]=0;
	t->regs[MHISTATUS/4]=0;
	t->regs[(0x100+BHI_EXECENV)/4]=MHI_EE_PBL;
	t->config[0x52]&=~1U;
	return pci_clear_master_checked(&t->pci);
}

/* Without chip parameters there is no SoC reset, so these reach MHI recovery. */
static bool mhi_recovery(enum power_mode mode){
	return mode==RESET_PENDING||mode==SYSERR||mode==WARM;
}

static int run_case(enum power_mode mode){
	static const uint8_t image[]={1,2,3,4};
	static const mhi_channel_config channels[]={
		{.num=0,.name="IPCR",.num_elements=8,.dir=DMA_TO_DEVICE,.ee_mask=BIT(MHI_EE_AMSS)},
		{.num=1,.name="IPCR",.num_elements=8,.dir=DMA_FROM_DEVICE,.ee_mask=BIT(MHI_EE_AMSS)},
	};
	static const mhi_event_config events[]={{.num_elements=8}};
	static const mhi_controller_config config={.max_channels=2,.num_channels=2,.ch_cfg=channels,
		.num_events=1,.event_cfg=events};
	struct power_test*t=zalloc(sizeof(*t));
	struct ath12k_pci_snapshot snapshot;
	int r=ENOMEM,cleanup;
	if(!t)return r;
	t->mode=mode;
	t->host=(pci_host_bridge){.sysdata=t,.ops={.read=config_read,.write=config_write}};
	t->host.domain.host=&t->host;
	t->bus.domain=&t->host.domain;
	t->pci=(pci_dev){.bus=&t->bus,.dev=&t->dev,.pcie_cap=0x80,.msi_cap=0x50,.irq_mode=PCI_IRQ_MSI,.msi_vectors=1,
		.resource={{.assigned=true,.flags=PCI_RESOURCE_MEM,.size=sizeof(t->regs),.virt=t->regs}}};
	t->ar=(struct ath12k_pci){.pdev=&t->pci,.bar=t->regs,.bar_size=sizeof(t->regs),
		.hw=mhi_recovery(mode)?NULL:ath12k_hw_params_find(0x17cb,mode>=TARGET_COLD?0x1107:0x110e,2)};
	static const uint32_t offsets[]={0x1e081b0,0x1e40304,0x1e08228,0x1f8031c,
		0x1f80504,0x1f8060c,0x3008,0x1f80500};
	for(unsigned i=0;i<ARRAY_SIZE(offsets);i++)t->target[i].off=offsets[i];
	*target_reg(t,0x1f80504)=0x1234;
	*target_reg(t,0x1f8031c)=4;
	t->regs[0x360/4]=t->regs[0x368/4]=t->regs[0x394/4]=t->regs[0x39c/4]=UINT32_MAX;
	put32(t->config+PCI_COMMAND,PCI_STATUS_CAP_LIST<<16);
	t->config[PCI_CAPABILITY_LIST]=0x50;
	put32(t->config+0x50,PCI_CAP_ID_MSI|(0x80<<8));
	put32(t->config+0x80,PCI_CAP_ID_EXP|(2<<16));
	put32(t->config+0x90,3|((PCI_EXP_LNKSTA_DLLLA|0x23U)<<16));
	t->ar.mhi=(mhi_controller){.cntrl_dev=&t->dev,.reg_len=sizeof(t->regs),.iova_stop=UINT64_MAX,
		.read_reg=read_reg,.write_reg=write_reg,.reset=reset,.priv=t,.fw_data=image,.fw_size=sizeof(image),
		.sbl_size=4,.seg_len=4};
	t->regs[0]=sizeof(t->regs);
	t->regs[2]=0x1000000;
	t->regs[BHIOFF/4]=0x100;
	t->regs[BHIEOFF/4]=0x200;
	t->regs[(0x100+BHI_INTVEC)/4]=UINT32_MAX;
	if(mode==RESET_PENDING)t->regs[MHICTRL/4]=2;
	if(mode==SYSERR||mode==RESET_REFUSED)t->regs[MHISTATUS/4]=(MHI_STATE_SYS_ERR<<8)|4;
	if(mode==WARM)t->regs[(0x100+BHI_EXECENV)/4]=MHI_EE_AMSS;
	if(mode==ABSENT)t->regs[BHIOFF/4]=UINT32_MAX;
	if(mode==ZERO_BHI)t->regs[BHIOFF/4]=0;
	CHECK(!mhi_register_controller(&t->ar.mhi,&config));
	r=ath12k_pci_start(&t->ar);
	if(mode==ABSENT||mode==ZERO_BHI){
		CHECK(r==(mode==ABSENT?ENODEV:ERANGE)&&!t->downloaded&&!dma_device_has_mappings(&t->dev));
		CHECK(!strcmp(t->ar.stage,"MHI BHI offset")&&t->ar.mmio_error==r&&t->ar.error_offset==BHIOFF);
		ath12k_pci_snapshot(&t->ar,&snapshot);
		CHECK(snapshot.mhi[4]==t->regs[BHIOFF/4]&&snapshot.mhi[3]==0&&snapshot.mapped==0x3f03f);
		CHECK(t->ar.error_offset==BHIOFF&&snapshot.mhi[6]==UINT32_MAX);
		t->config_error=true;
		ath12k_pci_snapshot(&t->ar,&snapshot);
		CHECK(snapshot.command_error==EIO&&snapshot.link_error==EIO&&snapshot.msi_error==EIO);
		CHECK(!snapshot.mapped&&snapshot.mhi[3]==UINT32_MAX);
		t->config_error=false;
	}else if(mode==TARGET_RESET_READ_REFUSED){
		CHECK(r==EIO&&!t->downloaded&&!t->resets&&!dma_device_has_mappings(&t->dev));
		CHECK(t->soc_resets==2&&!(*target_reg(t,0x3008)&1));
		CHECK(t->ar.mmio_error==EIO&&t->ar.error_offset==0x3008);
	}else if(mode==TARGET_READ_REFUSED||mode==TARGET_WARM_REFUSED){
		CHECK(r==EIO&&!t->downloaded&&!t->resets&&!dma_device_has_mappings(&t->dev));
		CHECK(t->ar.mmio_error==EIO&&t->ar.error_offset==(mode==TARGET_READ_REFUSED?0x1e081b0U:0x1f80504U));
	}else if(mode==COMMAND_REFUSED||mode==MSI_REFUSED){
		CHECK(r==EIO&&!t->downloaded&&!dma_device_has_mappings(&t->dev));
		CHECK(!strcmp(t->ar.stage,mode==COMMAND_REFUSED?"PCI bus master":"MSI enable"));
	}else if(mode==RESET_REFUSED){
		CHECK(r==EBUSY&&t->resets==1&&!t->downloaded&&!dma_device_has_mappings(&t->dev));
		CHECK(!strcmp(t->ar.stage,"MHI controller reset"));
	}else{
		CHECK(!r&&t->downloaded&&!t->bad_order);
		CHECK(t->ar.aspm_saved&&t->ar.link_control==3);
		CHECK(t->ar.mhi.host->phase==MHI_BOOT_BHI&&!memcmp(t->ar.mhi.host->sbl.buf,image,4));
		CHECK(t->resets==(mode==RESET_PENDING?0U:1U));
		if(t->ar.hw)CHECK(t->soc_resets==2&&!(*target_reg(t,0x3008)&1));
		if(mode==RESET_PENDING)CHECK(t->ctrl_reads>=2);
		t->regs[(0x200+BHIE_TXVECSTATUS)/4]=0x80000002;
		t->regs[(0x200+BHIE_RXVECSTATUS)/4]=0xc0000001;
		ath12k_pci_snapshot(&t->ar,&snapshot);
		CHECK(snapshot.mapped==0x3ffff&&(snapshot.command&6)==6&&(snapshot.msi&1)&&!(snapshot.link&3));
		CHECK(snapshot.mhi[16]==0x80000002&&snapshot.mhi[17]==0xc0000001);
		t->config[PCI_COMMAND]&=~PCI_COMMAND_MEMORY;
		ath12k_pci_snapshot(&t->ar,&snapshot);
		CHECK(!snapshot.mapped&&snapshot.mhi[3]==UINT32_MAX);
		t->config[PCI_COMMAND]|=PCI_COMMAND_MEMORY;
	}
	r=0;
out:
	if(t->ar.mhi.host){
		cleanup=mhi_unregister_controller(&t->ar.mhi);
		if(cleanup)return cleanup;
	}
	cleanup=pci_clear_master_checked(&t->pci);
	if(!r)r=cleanup;
	if(dma_device_has_mappings(&t->dev))return EBUSY;
	free(t);
	return r;
}

/* Once a reboot has begun its notifier may still run, so remove must keep ar. */
static int reboot_detach_case(void){
	static struct ath12k_pci ar;
	int r=0;
	memset(&ar,0,sizeof(ar));
	/* Probe fails on this: a device that cannot quiesce at reboot is not bound. */
	kern_reboot_notify_test_freeze(true);
	CHECK(ath12k_pci_reboot_attach(&ar)==EBUSY&&!ar.reboot_registered);
	kern_reboot_notify_test_freeze(false);
	CHECK(!ath12k_pci_reboot_attach(&ar)&&ar.reboot_registered);
	kern_reboot_notify_test_freeze(true);
	CHECK(ath12k_pci_reboot_detach(&ar)==EBUSY&&ar.reboot_registered);
	kern_reboot_notify_test_freeze(false);
	CHECK(!ath12k_pci_reboot_detach(&ar)&&!ar.reboot_registered);
out:
	kern_reboot_notify_test_freeze(false);
	if(ar.reboot_registered&&ath12k_pci_reboot_detach(&ar))r=EIO;
	return r;
}

static unsigned publish_runs;

static void publish_work(work_struct*work){
	(void)work;
	__atomic_add_fetch(&publish_runs,1,__ATOMIC_RELAXED);
}

/* A reboot that reaches the notifier before probe's last step leaves ar unpublished and idle. */
static int reboot_publish_case(void){
	static struct ath12k_pci ar;
	static pci_dev pdev;
	int r=0;
	memset(&ar,0,sizeof(ar));
	memset(&pdev,0,sizeof(pdev));
	publish_runs=0;
	ar.pdev=&pdev;
	ar.stopping=true;
	mutex_init(&ar.reboot_lock,"ath12k-reboot-test");
	ar.queue=alloc_ordered_workqueue("ath12k-reboot-test",0);
	CHECK(ar.queue!=NULL);
	INIT_DELAYED_WORK(&ar.work,publish_work);
	ath12k_pci_reboot_quiesce(&ar);
	CHECK(ar.rebooting&&!ath12k_pci_publish(&ar));
	(void)flush_delayed_work(&ar.work);
	CHECK(!publish_runs&&ar.stopping&&!pci_get_drvdata(&pdev));
	ar.rebooting=false;
	CHECK(ath12k_pci_publish(&ar)&&!ar.stopping&&pci_get_drvdata(&pdev)==&ar);
	(void)flush_delayed_work(&ar.work);
	CHECK(publish_runs==1);
out:
	if(ar.queue){
		cancel_delayed_work_sync(&ar.work);
		destroy_workqueue(ar.queue);
	}
	pci_set_drvdata(&pdev,NULL);
	return r;
}

static int ath12k_pci_power_selftest(void){
	int r;
	if((r=reboot_publish_case()))return r;
	for(unsigned i=COLD;i<=TARGET_RESET_READ_REFUSED;i++)if((r=run_case(i)))return r;
	if((r=reboot_detach_case()))return r;
	log_info("ath12k PCI power self-test: %u checks passed",checks);
	return 0;
}

REGISTER_DRIVER_SELFTEST(ath12k_pci_power,"ath12k-pci-power","ath12k PCI MHI power-up ordering",
	ath12k_pci_power_selftest,SELFTEST_DEFAULT);
