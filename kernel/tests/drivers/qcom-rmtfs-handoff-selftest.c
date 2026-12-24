/* SPDX-License-Identifier: GPL-2.0-only */
#define TAG "qcom-rmtfs-handoff-test"
#include<defines.h>
#include<errno.h>
#include<string.h>
#include<kernel/core/log.h>
#include<kernel/tests/selftest.h>
#include"../../drivers/soc/qcom/rmtfs-mem.h"

#define HLOS_ONLY (UINT64_C(1)<<QCOM_SCM_VMID_HLOS)
#define WITH_MODEM (HLOS_ONLY|UINT64_C(1)<<QCOM_SCM_VMID_MSS_MSA)

static unsigned assigns;
static int assign_error;
static uint64_t assign_from,assign_to;

static int fake_assign(uint64_t address,size_t size,uint64_t*source,const qcom_scm_vmperm*destination,unsigned count){
	uint64_t next=0;
	if(address!=UINT64_C(0x90000000)||size!=4096)return EINVAL;
	for(unsigned i=0;i<count;i++)next|=UINT64_C(1)<<destination[i].vmid;
	assigns++;
	assign_from=*source,assign_to=next;
	if(assign_error)return assign_error;
	*source=next;
	return 0;
}

static int rmtfs_handoff_selftest(void){
	static device dev,other;
	static qcom_rmtfs_mem mem;
	device_handoff_participant*p=&mem.handoff;
	const device_handoff_ops*ops;
	unsigned passed=0,failed=0;
	void*prepared=NULL;
	#define check(condition,message) do{if(condition)passed++;else{failed++;log_error("FAIL: %s",message);}}while(0)
	memzero(&mem,sizeof(mem));
	assigns=0,assign_error=0;
	strcpy(dev.id,"rmtfs-handoff-test");
	spinlock_init(&mem.lock);
	mem.dev=&dev;
	mem.assign=fake_assign;
	mem.physical=UINT64_C(0x90000000);
	mem.size=4096;
	mem.target[0]=(qcom_scm_vmperm){.vmid=QCOM_SCM_VMID_HLOS,.perm=QCOM_SCM_PERM_RW};
	mem.target[1]=(qcom_scm_vmperm){.vmid=QCOM_SCM_VMID_MSS_MSA,.perm=QCOM_SCM_PERM_RW};
	mem.target_count=2;
	mem.ownership=WITH_MODEM;
	mem.assignment_active=true;
	mem.ready=true;

	check(!rmtfs_handoff_register(&mem)&&!p->registered,"a fixed carveout takes no part in the handoff");
	mem.dma_cpu=&mem;
	check(!rmtfs_handoff_register(&mem)&&p->registered,"an allocated buffer takes part in the handoff");
	if(!p->registered)goto out;
	ops=p->ops;
	check(ops->owns_dma(p,NULL,&dev)&&!ops->owns_dma(p,NULL,&other),"it covers the DMA of its own device only");
	check(!ops->prepare(p,&prepared)&&prepared==&mem&&!assigns,"prepare changes nothing");

	check(rmtfs_lend(&mem,5)&&rmtfs_lend(&mem,5),"a modem may ask for its buffer again");
	check(!rmtfs_lend(&mem,6)&&mem.lent_node==5,"another node does not get a buffer that is in use");
	rmtfs_lend_end(&mem,6);
	check(ops->drain(p,prepared)==EBUSY&&!assigns,"a running modem keeps the buffer and refuses the handoff");
	ops->rollback(p,prepared);
	check(!assigns&&mem.ready&&mem.ownership==WITH_MODEM,"its rollback leaves the buffer shared");
	rmtfs_lend_end(&mem,5);
	check(rmtfs_lend(&mem,6),"another node gets it once the first is offline");
	rmtfs_lend_end(&mem,6);

	assign_error=EIO;
	check(ops->drain(p,prepared)==EIO&&assigns==1&&!mem.ready,"a failed reclaim refuses the handoff");
	check(ops->stop(p,prepared)==EBUSY,"a buffer that was not reclaimed never passes the last check");
	ops->rollback(p,prepared);
	check(assigns==1&&mem.ready&&mem.ownership==WITH_MODEM,"its rollback opens the service again");

	assign_error=0;
	check(!ops->drain(p,prepared)&&assigns==2&&assign_from==WITH_MODEM&&assign_to==HLOS_ONLY,
		"drain takes the buffer back from the modem");
	check(!mem.ready,"the address is no longer given out");
	check(!ops->drain(p,prepared)&&assigns==2,"a second drain has nothing to take back");
	check(!ops->stop(p,prepared),"a reclaimed buffer passes the last check");

	assign_error=EIO;
	ops->rollback(p,prepared);
	check(assigns==3&&!mem.ready&&mem.ownership==HLOS_ONLY,"a failed rollback keeps the service closed");
	assign_error=0;
	ops->rollback(p,prepared);
	check(assigns==4&&mem.ready&&assign_from==HLOS_ONLY&&mem.ownership==WITH_MODEM,
		"a repeated rollback shares the buffer again");
	ops->rollback(p,prepared);
	check(assigns==4&&mem.ready,"one more rollback changes nothing");
	ops->release(p,prepared);

	mem.assignment_active=false;
	mem.ownership=HLOS_ONLY;
	check(!ops->drain(p,prepared)&&assigns==4&&!ops->stop(p,prepared),"a buffer that was never shared just closes");
	ops->rollback(p,prepared);
	check(assigns==4&&mem.ready,"and opens again without an assignment");
	check(!rmtfs_handoff_unregister(&mem)&&!p->registered,"removal withdraws the participant");
	check(!rmtfs_handoff_unregister(&mem),"a second removal is harmless");
out:
	#undef check
	log_info("Qualcomm RMTFS handoff self test: %u passed, %u failed",passed,failed);
	return failed?EIO:0;
}

REGISTER_DRIVER_SELFTEST(qcom_rmtfs_handoff,"qcom-rmtfs-handoff",
	"Qualcomm RMTFS shared buffer handoff",rmtfs_handoff_selftest,SELFTEST_DEFAULT);
