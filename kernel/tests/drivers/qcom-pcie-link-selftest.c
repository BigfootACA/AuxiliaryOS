/* SPDX-License-Identifier: GPL-2.0 */
#include "../../drivers/pci/qcom-dw/qcom-dw-pcie.h"
#include <kernel/task/sync.h>
#include <kernel/tests/selftest.h>
#include <kernel/core/boot.h>

static const qcom_pcie_cfg cfg={.ip=QCOM_PCIE_2_7_0,.downstream_binding=true};
static struct{
	qcom_pcie pcie;
	device owner;
	uint8_t config[PCI_CFG_SPACE_SIZE];
	completion entered,gate,published,canceled,diagnosed,released;
	unsigned prepares,publishes,releases,diagnoses,reacquires;
	int prepare_error,release_error,cancel_result,self_cancel_result;
	bool ready,hold,self_cancel,allow_reacquire;
}fixture;
static unsigned checks,failures;

static void check(bool ok,const char*message){
	checks++;
	if(!ok){failures++;log_error("PCIe link self-test: %s",message);}
}

static int config_read(pci_host_bridge*host,uint8_t bus,uint8_t devfn,
	unsigned where,unsigned size,uint32_t*value){
	(void)host;
	*value=UINT32_MAX;
	if(!bus&&!devfn&&where+size<=sizeof(fixture.config)){
		*value=0;
		memcpy(value,fixture.config+where,size);
	}
	return 0;
}

static int config_write(pci_host_bridge*host,uint8_t bus,uint8_t devfn,
	unsigned where,unsigned size,uint32_t value){
	(void)host;
	if(!bus&&!devfn&&where+size<=sizeof(fixture.config)&&
		!(where>=0x10&&where<0x28)&&where!=0x30)
		memcpy(fixture.config+where,&value,size);
	return 0;
}

static int prepare(qcom_pcie*pcie){
	(void)pcie;
	fixture.prepares++;
	complete(&fixture.entered);
	if(fixture.hold){
		int r=wait_for_completion(&fixture.gate);
		if(r)return r;
	}
	return fixture.prepare_error;
}

static bool ready(qcom_pcie*pcie){
	(void)pcie;
	return __atomic_load_n(&fixture.ready,__ATOMIC_ACQUIRE);
}

static int publish(qcom_pcie*pcie){
	int r;
	fixture.publishes++;
	if(fixture.self_cancel)fixture.self_cancel_result=qcom_pcie_cancel_link(pcie);
	r=pci_register_host_bridge(&pcie->host);
	if(!r)pcie->host_registered=true;
	complete(&fixture.published);
	return r;
}

static int release(qcom_pcie*pcie){
	fixture.releases++;
	complete(&fixture.released);
	if(fixture.release_error)return fixture.release_error;
	if(pcie->host_registered){
		int r=pci_unregister_host_bridge(&pcie->host);
		if(r)return r;
		pcie->host_registered=false;
	}
	return 0;
}

static void diagnose(qcom_pcie*pcie){
	(void)pcie;
	fixture.diagnoses++;
	complete(&fixture.diagnosed);
}

static int reacquire(qcom_pcie*pcie){
	(void)pcie;
	fixture.reacquires++;
	if(!__atomic_load_n(&fixture.allow_reacquire,__ATOMIC_ACQUIRE))return EPROBE_DEFER;
	fixture.prepare_error=0;
	return 0;
}

static const struct qcom_pcie_link_ops ops={
	.prepare=prepare,.ready=ready,.publish=publish,.release=release,.diagnose=diagnose,
	.reacquire=reacquire,
};

static void init_fixture(void){
	uint32_t id=0x110e17cb;
	memzero(&fixture,sizeof(fixture));
	fixture.owner.status=DEVICE_PROBING;
	strlcpy(fixture.owner.id,"qcom-pcie-link-test",sizeof(fixture.owner.id));
	spinlock_init(&fixture.owner.lock);
	fixture.pcie.dev=&fixture.owner;
	fixture.pcie.cfg=&cfg;
	fixture.pcie.host.domain.number=0xf710;
	fixture.pcie.host.ops.read=config_read;
	fixture.pcie.host.ops.write=config_write;
	fixture.config[0xb]=2;
	fixture.config[0xa]=0x80;
	memcpy(fixture.config,&id,sizeof(id));
	completion_init(&fixture.entered,"pcie-link-enter");
	completion_init(&fixture.gate,"pcie-link-gate");
	completion_init(&fixture.published,"pcie-link-publish");
	completion_init(&fixture.canceled,"pcie-link-cancel");
	completion_init(&fixture.diagnosed,"pcie-link-diagnose");
	completion_init(&fixture.released,"pcie-link-release");
}

static int cancel_main(void*data){
	(void)data;
	fixture.cancel_result=qcom_pcie_cancel_link(&fixture.pcie);
	complete(&fixture.canceled);
	return 0;
}

static int qcom_pcie_link_selftest(void){
	qcom_pcie*pcie=&fixture.pcie;
	task*canceler;
	int r,code;
	if(!kernel_boot_completed()){
		init_fixture();
		fixture.owner.status=DEVICE_STARTED;
		pcie->deferred.wait_boot=true;
		if((r=qcom_pcie_defer_link(pcie,&ops)))return r;
		flush_delayed_work(&pcie->deferred.work);
		check(!fixture.prepares&&!fixture.publishes&&!pcie->deferred.error,
			"endpoint boot deferral leaves power, link and enumeration untouched");
		if((r=qcom_pcie_cancel_link(pcie)))return r;
	}
	init_fixture();
	if((r=qcom_pcie_defer_link(pcie,&ops)))return r;
	flush_delayed_work(&pcie->deferred.work);
	check(!fixture.prepares&&!pcie->host_registered,
		"probe returns before endpoint power or PCI registration and work waits for STARTED");
	pcie->deferred.timeout_ms=0;
	__atomic_store_n(&fixture.owner.status,DEVICE_STARTED,__ATOMIC_RELEASE);
	if((r=wait_for_completion_timeout(&fixture.diagnosed,1000)))return r;
	flush_delayed_work(&pcie->deferred.work);
	check(fixture.prepares==1&&fixture.diagnoses==1&&!fixture.publishes&&
		!pcie->host_registered&&pcie->deferred.timed_out,
		"timeout records state once and preserves a pending link without an empty PCI scan");
	flush_delayed_work(&pcie->deferred.work);
	check(fixture.prepares==1&&fixture.diagnoses==1,"pending polling does not cycle endpoint power or flood diagnostics");
	fixture.self_cancel=true;
	__atomic_store_n(&fixture.ready,true,__ATOMIC_RELEASE);
	if((r=wait_for_completion_timeout(&fixture.published,1000)))return r;
	flush_delayed_work(&pcie->deferred.work);
	check(pcie->deferred.completed&&pcie->host_registered&&fixture.publishes==1&&
		pcie->host.device_count==1,"late link-up publishes a real PCI endpoint exactly once");
	check(fixture.self_cancel_result==EBUSY,"worker cannot synchronously destroy its own queue");
	if((r=qcom_pcie_cancel_link(pcie))||(r=release(pcie)))return r;
	check(!pcie->deferred.queue&&!pcie->host_registered,"remove joins work before releasing PCI state");
	init_fixture();
	if((r=qcom_pcie_defer_link(pcie,&ops))||(r=qcom_pcie_cancel_link(pcie)))return r;
	check(!fixture.prepares&&!fixture.publishes&&!pcie->deferred.queue,"remove cancels pending work before power-on");
	init_fixture();
	fixture.hold=true;
	fixture.ready=true;
	if((r=qcom_pcie_defer_link(pcie,&ops)))return r;
	__atomic_store_n(&fixture.owner.status,DEVICE_STARTED,__ATOMIC_RELEASE);
	if((r=wait_for_completion_timeout(&fixture.entered,1000)))return r;
	canceler=task_create_kernel_ex("pcie-link-cancel",cancel_main,NULL,TASK_PRIORITY_DEFAULT,false);
	if(!canceler)return ENOMEM;
	if((r=task_start(canceler)))return r;
	for(unsigned i=0;i<100&&!__atomic_load_n(&pcie->deferred.stopping,__ATOMIC_ACQUIRE);i++)task_msleep(1);
	check(pcie->deferred.stopping&&!fixture.publishes,"remove waits for an in-flight power callback");
	complete(&fixture.gate);
	if((r=wait_for_completion_timeout(&fixture.canceled,1000))||(r=task_join(canceler,&code)))return r;
	check(!fixture.cancel_result&&!fixture.publishes&&!pcie->deferred.queue,
		"cancel during power-on prevents late publication and rearming");
	init_fixture();
	fixture.prepare_error=EIO;
	fixture.release_error=EBUSY;
	if((r=qcom_pcie_defer_link(pcie,&ops)))return r;
	__atomic_store_n(&fixture.owner.status,DEVICE_STARTED,__ATOMIC_RELEASE);
	if((r=wait_for_completion_timeout(&fixture.released,1000)))return r;
	flush_delayed_work(&pcie->deferred.work);
	check(pcie->deferred.error==EBUSY&&fixture.owner.remove_pending&&
		!fixture.publishes&&fixture.releases==1,"failed rollback retains device cleanup for retry");
	if((r=qcom_pcie_cancel_link(pcie)))return r;
	fixture.release_error=0;
	if((r=release(pcie)))return r;
	check(fixture.releases==2,"remove retries a previously refused cleanup");
	init_fixture();
	fixture.prepare_error=EPROBE_DEFER;
	fixture.ready=true;
	if((r=qcom_pcie_defer_link(pcie,&ops)))return r;
	__atomic_store_n(&fixture.owner.status,DEVICE_STARTED,__ATOMIC_RELEASE);
	if((r=wait_for_completion_timeout(&fixture.released,1000)))return r;
	flush_delayed_work(&pcie->deferred.work);
	check(!pcie->deferred.error&&pcie->deferred.refresh&&fixture.releases>=1&&!fixture.publishes,
		"supplier deferral cleans up and remains retryable without publishing PCI devices");
	__atomic_store_n(&fixture.allow_reacquire,true,__ATOMIC_RELEASE);
	if((r=wait_for_completion_timeout(&fixture.published,1000)))return r;
	flush_delayed_work(&pcie->deferred.work);
	check(pcie->deferred.completed&&fixture.reacquires>=1&&fixture.prepares==2&&fixture.publishes==1,
		"deferred supplier recovery reacquires resources before powering and enumerating again");
	if((r=qcom_pcie_cancel_link(pcie))||(r=release(pcie)))return r;
	log_info("PCIe link self-test: %u checks, %u failures",checks,failures);
	return failures?EIO:0;
}

REGISTER_DRIVER_SELFTEST(qcom_pcie_link,"qcom-pcie-link","Qualcomm deferred PCIe enumeration",
	qcom_pcie_link_selftest,SELFTEST_DEFAULT);
