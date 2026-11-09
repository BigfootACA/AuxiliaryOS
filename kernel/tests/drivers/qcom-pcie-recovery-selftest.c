// SPDX-License-Identifier: LGPL-3.0-or-later
#include"../../drivers/pci/qcom-dw/qcom-dw-pcie.h"
#undef TAG
#define TAG "qcom-pcie-recovery-test"
#include<kernel/tests/selftest.h>

static qcom_pcie recovery_pcie;
static qcom_pcie_cfg recovery_cfg;
static device recovery_dev;

static void recovery_setup(void){
	memzero(&recovery_pcie,sizeof(recovery_pcie));
	memzero(&recovery_dev,sizeof(recovery_dev));
	recovery_cfg=(qcom_pcie_cfg){.ip=QCOM_PCIE_1_21_0};
	strlcpy(recovery_dev.id,"qcom-pcie-recovery-test",sizeof(recovery_dev.id));
	recovery_dev.data=&recovery_pcie;
	recovery_pcie.dev=&recovery_dev;
	recovery_pcie.cfg=&recovery_cfg;
	spinlock_init(&recovery_pcie.config_lock);
	recovery_pcie.host.sysdata=&recovery_pcie;
	recovery_pcie.host.bus_start=0;
	recovery_pcie.host.bus_end=1;
}

static void recovery_freeze_cases(unsigned*passed,unsigned*failed){
	static uint8_t dbi[0x1000];
	static uint8_t config[0x1000];
	pci_host_bridge*host;
	uint32_t value=0;
	#define check(ok,what) do{if(ok)(*passed)++;else{(*failed)++;log_error("FAIL: recovery: %s",what);}}while(0)
	recovery_setup();
	host=&recovery_pcie.host;
	recovery_pcie.dbi=dbi;
	recovery_pcie.dbi_size=sizeof(dbi);
	recovery_pcie.config=config;
	recovery_pcie.config_size=sizeof(config);
	mmio_write32(dbi+PCI_VENDOR_ID,0x1234);
	check(qcom_pcie_config_read(host,0,0,PCI_VENDOR_ID,2,&value)==0&&value==0x1234,
		"reads the root DBI while the link is up");
	__atomic_store_n(&recovery_pcie.link_down,true,__ATOMIC_RELEASE);
	value=0;
	check(qcom_pcie_config_read(host,0,0,PCI_VENDOR_ID,2,&value)==0&&value==UINT16_MAX,
		"returns all ones from a frozen link");
	mmio_write32(dbi+PCI_VENDOR_ID,0x5678);
	check(qcom_pcie_config_write(host,0,0,PCI_VENDOR_ID,2,0x9abc)==0&&
		mmio_read32(dbi+PCI_VENDOR_ID)==0x5678,
		"drops configuration writes while the link is down");
	check(qcom_pcie_config_read(host,1,0,PCI_VENDOR_ID,2,&value)==0&&value==UINT16_MAX,
		"never walks the bus below a frozen link");
	__atomic_store_n(&recovery_pcie.link_down,false,__ATOMIC_RELEASE);
	mmio_write32(dbi+PCI_VENDOR_ID,0x1234);
	value=0;
	check(qcom_pcie_config_read(host,0,0,PCI_VENDOR_ID,2,&value)==0&&value==0x1234,
		"restores configuration access after recovery");
	#undef check
}

static void recovery_event_cases(unsigned*passed,unsigned*failed){
	qcom_pcie*pcie;
	#define check(ok,what) do{if(ok)(*passed)++;else{(*failed)++;log_error("FAIL: recovery: %s",what);}}while(0)
	recovery_setup();
	pcie=&recovery_pcie;
	check(!qcom_pcie_recovery_active(pcie),"stays inactive without a link-down signal");
	check(!qcom_pcie_recovery_event(pcie),"ignores events on an inactive controller");
	check(pcie->recovery.events==0,"counts no events while inactive");
	pcie->recovery.enabled=true;
	spinlock_init(&pcie->recovery.lock);
	check(qcom_pcie_recovery_event(pcie),"queues the first link-down event");
	check(pcie->recovery.pending&&pcie->recovery.events==1,
		"marks the first event pending");
	check(!qcom_pcie_recovery_event(pcie)&&pcie->recovery.events==2&&
		pcie->recovery.pending,"coalesces a second event into the pending work");
	check(!qcom_pcie_recovery_event(pcie)&&pcie->recovery.events==3,
		"counts a burst without queuing it");
	pcie->recovery.pending=false;
	pcie->recovery.stopping=true;
	check(!qcom_pcie_recovery_event(pcie)&&pcie->recovery.events==3,
		"stops accepting events during removal");
	check(qcom_pcie_recovery_active(pcie),"remains active until the stop path runs");
	__atomic_store_n(&pcie->recovery.enabled,false,__ATOMIC_RELEASE);
	pcie->recovery.stopping=false;
	check(!qcom_pcie_recovery_event(pcie),"rejects an event after teardown");
	recovery_setup();
	pcie=&recovery_pcie;
	pcie->port_count=1;
	pcie->ports[0].powered=true;
	check(qcom_pcie_power_phys(pcie)==0,
		"link recovery does not power an already powered PHY again");
	#undef check
}

static void recovery_init_cases(unsigned*passed,unsigned*failed){
	static const qcom_pcie_ip unsupported[]={QCOM_PCIE_1_9_0,QCOM_PCIE_1_34_0};
	qcom_pcie*pcie;
	#define check(ok,what) do{if(ok)(*passed)++;else{(*failed)++;log_error("FAIL: recovery: %s",what);}}while(0)
	for(unsigned i=0;i<ARRAY_SIZE(unsupported);i++){
		recovery_setup();
		recovery_cfg.ip=unsupported[i];
		pcie=&recovery_pcie;
		check(qcom_pcie_recovery_init(pcie)==0&&!qcom_pcie_recovery_active(pcie),
			"keeps link-down recovery off other register sets");
	}
	recovery_setup();
	pcie=&recovery_pcie;
	check(qcom_pcie_recovery_init(pcie)==0&&!qcom_pcie_recovery_active(pcie),
		"needs a DT link-down signal on the 1.21 register set");
	qcom_pcie_recovery_stop(pcie);
	check(!qcom_pcie_recovery_active(pcie),"stops an inactive controller safely");
	#undef check
}

static int qcom_pcie_recovery_selftest(void){
	unsigned passed=0,failed=0;
	recovery_freeze_cases(&passed,&failed);
	recovery_event_cases(&passed,&failed);
	recovery_init_cases(&passed,&failed);
	log_info("qcom-pcie-recovery self test done: %u passed, %u failed",passed,failed);
	return failed?EIO:0;
}
REGISTER_DRIVER_SELFTEST(qcom_pcie_recovery,"qcom-pcie-recovery","Qualcomm PCIe link-down recovery contract",qcom_pcie_recovery_selftest,SELFTEST_ALLOW_ENODEV);
