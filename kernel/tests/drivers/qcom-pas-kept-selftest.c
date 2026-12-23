/* SPDX-License-Identifier: GPL-2.0-only */
#define TAG "qcom-pas-kept-test"
#include<kernel/tests/selftest.h>
#include"../../drivers/remoteproc/qcom-q6v5-pas/qcom-q6v5-pas.h"

/*
 * A shared region the previous OS had assigned is returned to HLOS from
 * {HLOS, remote} once our remote is stopped: one SCM attempt, kept on refusal,
 * untouched while the remote still runs. Other regions keep the usual path.
 */
static struct{
	unsigned calls,dst_count;
	uint64_t src,src_after;
	qcom_scm_vmperm dst;
	int error;
}fake;

static int fake_assign(uint64_t phys,size_t size,uint64_t*owners,const qcom_scm_vmperm*next,unsigned count){
	(void)phys,(void)size;
	fake.calls++;
	fake.src=*owners;
	fake.dst_count=count;
	if(count)fake.dst=next[0];
	if(fake.error)return fake.error;
	*owners=UINT64_C(1)<<next[0].vmid;
	fake.src_after=*owners;
	return 0;
}

static const qcom_pas_data cdsp={
	.pas_id=18,.region_assign_idx=2,.region_assign_count=1,
	.region_assign_shared=true,.region_assign_vmid=QCOM_SCM_VMID_CDSP,
};

static unsigned passed,failed;
static void check(bool good,const char*what){
	if(good)passed++;
	else failed++,log_error("FAIL: %s",what);
}

static void kept_region(qcom_pas*pas,device*dev){
	*pas=(qcom_pas){.dev=dev,.desc=&cdsp,.assign_mem=fake_assign,.assigned_count=1};
	pas->region_assign_phys[0]=0x81800000U,pas->region_assign_size[0]=0x200000U;
	pas->region_assign_kept[0]=true;
	fake=(typeof(fake)){0};
}

static int qcom_pas_kept_selftest(void){
	static device dev;
	static qcom_pas pas;
	const uint64_t shared=UINT64_C(1)<<QCOM_SCM_VMID_HLOS|UINT64_C(1)<<QCOM_SCM_VMID_CDSP;
	passed=failed=0;
	strlcpy(dev.id,"cdsp-kept-test",sizeof(dev.id));
	kept_region(&pas,&dev);
	check(!qcom_pas_unassign_memory(&pas)&&fake.calls==1U&&fake.src==shared&&fake.dst_count==1U&&
		fake.dst.vmid==QCOM_SCM_VMID_HLOS&&fake.dst.perm==QCOM_SCM_PERM_RW&&
		!pas.region_assign_kept[0]&&!pas.assigned_count,
		"a stopped remote returns the kept region from {HLOS, CDSP} to HLOS");
	kept_region(&pas,&dev);
	fake.error=EINVAL;
	check(qcom_pas_unassign_memory(&pas)==EINVAL&&fake.calls==1U&&
		pas.region_assign_kept[0]&&pas.assigned_count==1U,
		"a refused return keeps the region tracked after one attempt");
	kept_region(&pas,&dev);
	pas.rproc.private=&pas;
	fake.error=EINVAL;
	check(!qcom_pas_stop(&pas.rproc)&&fake.calls==1U&&
		pas.region_assign_kept[0]&&pas.assigned_count==1U,
		"a stopped remote succeeds while retaining a refused kept region");
	fake.calls=0;
	check(!qcom_pas_assign_memory(&pas)&&!fake.calls&&pas.assigned_count==1U,
		"a retry reuses the retained kept region without a new assignment");
	kept_region(&pas,&dev);
	pas.main_started=true;
	check(qcom_pas_unassign_memory(&pas)==EBUSY&&!fake.calls&&
		pas.region_assign_kept[0]&&pas.assigned_count==1U,
		"a running remote keeps the region without an SCM call");
	kept_region(&pas,&dev);
	pas.region_assign_kept[0]=false;
	pas.region_assign_owners[0]=shared;
	check(!qcom_pas_unassign_memory(&pas)&&fake.calls==1U&&fake.src==shared&&!pas.assigned_count,
		"a region this boot assigned is returned from its recorded owners as before");
	log_info("Qualcomm PAS kept-region self test: %u passed, %u failed",passed,failed);
	return failed?EIO:0;
}

REGISTER_DRIVER_SELFTEST(qcom_pas_kept,"qcom-pas-kept","Qualcomm PAS region kept from the previous OS",
	qcom_pas_kept_selftest,SELFTEST_DEFAULT);
