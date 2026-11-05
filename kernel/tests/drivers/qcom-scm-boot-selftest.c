// SPDX-License-Identifier: GPL-2.0-only
#define TAG "qcom-scm-boot-test"
#include"../../drivers/soc/firmware/qcom-scm/scm-state.h"
#include<kernel/tests/selftest.h>
#include<errno.h>
#include<string.h>
#include<smccc.h>

typedef struct qcom_scm_boot_fixture{
	device dev;
	uint64_t extended[7];
	uint64_t calls[4][8];
	dma_addr_t extended_dma;
	unsigned count;
	unsigned extended_acquires,extended_releases;
	uint64_t statuses[4];
	uint64_t status;
}qcom_scm_boot_fixture;

static unsigned passed,failed;

static bool check(bool success,const char*description){
	if(success)passed++;
	else failed++,log_error("FAIL: %s",description);
	return success;
}

static uint64_t qcom_scm_boot_id(uint32_t service,uint32_t command,bool atomic){
	return ARM_SMCCC_CALL_VAL(atomic?ARM_SMCCC_FAST_CALL:ARM_SMCCC_STD_CALL,
		ARM_SMCCC_SMC_64,
		ARM_SMCCC_OWNER_SIP,QCOM_SCM_SMC_FNID(service,command));
}

static void qcom_scm_boot_smc(void*context,const uint64_t args[8],uint64_t result[4]){
	qcom_scm_boot_fixture*fixture=context;
	unsigned index=fixture->count++;
	memzero(result,sizeof(uint64_t)*4U);
	if(index<ARRAY_SIZE(fixture->calls))memcpy(fixture->calls[index],args,sizeof(fixture->calls[index]));
	result[0]=index<ARRAY_SIZE(fixture->statuses)?fixture->statuses[index]:fixture->status;
}

static int qcom_scm_boot_ext_acquire(void*context,device*dev,void**cpu,dma_addr_t*dma){
	qcom_scm_boot_fixture*fixture=context;
	(void)dev;
	fixture->extended_acquires++;
	memzero(fixture->extended,sizeof(fixture->extended));
	*cpu=fixture->extended,*dma=fixture->extended_dma;
	return 0;
}

static void qcom_scm_boot_ext_release(void*context,device*dev,void*cpu,dma_addr_t dma){
	qcom_scm_boot_fixture*fixture=context;
	(void)dev;
	if(cpu==fixture->extended&&dma==fixture->extended_dma)fixture->extended_releases++;
}

static void qcom_scm_boot_dma_sync(
	void*context,device*dev,dma_addr_t dma,size_t size,
	dma_direction direction,bool for_cpu
){
	(void)context,(void)dev,(void)dma,(void)size,(void)direction,(void)for_cpu;
}

static qcom_scm_test_transport qcom_scm_boot_transport(qcom_scm_boot_fixture*fixture){
	return (qcom_scm_test_transport){
		.context=fixture,.smc=qcom_scm_boot_smc,
		.ext_acquire=qcom_scm_boot_ext_acquire,
		.ext_release=qcom_scm_boot_ext_release,
		.dma_sync=qcom_scm_boot_dma_sync,
	};
}

static void qcom_scm_boot_reset(qcom_scm_boot_fixture*fixture,uint64_t status){
	memzero(fixture->calls,sizeof(fixture->calls));
	memzero(fixture->statuses,sizeof(fixture->statuses));
	fixture->extended_acquires=fixture->extended_releases=0;
	fixture->count=0,fixture->status=status;
}

static bool qcom_scm_boot_mc_tests(void){
	qcom_scm_boot_fixture fixture={.extended_dma=0x12345000U};
	qcom_scm_state scm={.dev=&fixture.dev,.convention=QCOM_SCM_CONVENTION_ARM_64};
	qcom_scm_test_transport transport=qcom_scm_boot_transport(&fixture);
	const uint64_t entry=0x40080000U;
	bool success=true;
	qcom_scm_boot_reset(&fixture,0);
	if(qcom_scm_set_boot_addr_state_with_transport(&scm,entry,0xfU,
	   QCOM_SCM_BOOT_MC_FLAG_COLDBOOT,&transport)||fixture.count!=1U||
	   fixture.calls[0][0]!=qcom_scm_boot_id(QCOM_SCM_SVC_BOOT,
		QCOM_SCM_BOOT_SET_ADDR_MC,false)||
	   fixture.calls[0][1]!=QCOM_SCM_ARGS(6)||fixture.calls[0][2]!=entry||
	   fixture.calls[0][3]!=UINT64_MAX||fixture.calls[0][4]!=UINT64_MAX||
	   fixture.calls[0][5]!=fixture.extended_dma||fixture.extended[0]!=UINT64_MAX||
	   fixture.extended[1]!=UINT64_MAX||
	   fixture.extended[2]!=QCOM_SCM_BOOT_MC_FLAG_COLDBOOT||
	   fixture.extended_acquires!=1U||fixture.extended_releases!=1U){
		log_error("multi-cpu cold boot arguments do not match Linux");
		success=false;
	}
	qcom_scm_boot_reset(&fixture,0);
	if(qcom_scm_set_boot_addr_state_with_transport(&scm,entry,0xfU,
	   QCOM_SCM_BOOT_MC_FLAG_WARMBOOT,&transport)||fixture.count!=1U||
	   fixture.calls[0][0]!=qcom_scm_boot_id(QCOM_SCM_SVC_BOOT,
		QCOM_SCM_BOOT_SET_ADDR_MC,false)||
	   fixture.extended[2]!=QCOM_SCM_BOOT_MC_FLAG_WARMBOOT||
	   fixture.extended_acquires!=1U||fixture.extended_releases!=1U){
		log_error("multi-cpu warm boot flags are wrong");
		success=false;
	}
	return check(success,"SET_ADDR_MC covers every affinity level and both boot kinds");
}

static bool qcom_scm_boot_fallback_tests(void){
	qcom_scm_boot_fixture fixture={.extended_dma=0x12345000U};
	qcom_scm_state scm={.dev=&fixture.dev,.convention=QCOM_SCM_CONVENTION_ARM_64};
	qcom_scm_test_transport transport=qcom_scm_boot_transport(&fixture);
	const uint64_t entry=0x40080000U;
	bool success=true;
	qcom_scm_boot_reset(&fixture,QCOM_SCM_EOPNOTSUPP);
	fixture.statuses[0]=QCOM_SCM_EOPNOTSUPP;
	fixture.statuses[1]=0;
	if(qcom_scm_set_boot_addr_state_with_transport(&scm,entry,0xfU,
	   QCOM_SCM_BOOT_MC_FLAG_COLDBOOT,&transport)||fixture.count!=2U||
	   fixture.calls[1][0]!=qcom_scm_boot_id(QCOM_SCM_SVC_BOOT,
		QCOM_SCM_BOOT_SET_ADDR,true)||
	   fixture.calls[1][1]!=QCOM_SCM_ARGS(2)||fixture.calls[1][2]!=0x29U||
	   fixture.calls[1][3]!=entry){
		log_error("cold boot legacy fallback flags were %#llx, expected 0x29",
			(unsigned long long)fixture.calls[1][2]);
		success=false;
	}
	qcom_scm_boot_reset(&fixture,QCOM_SCM_EOPNOTSUPP);
	fixture.statuses[0]=QCOM_SCM_EOPNOTSUPP;
	fixture.statuses[1]=0;
	if(qcom_scm_set_boot_addr_state_with_transport(&scm,entry,0xfU,
	   QCOM_SCM_BOOT_MC_FLAG_WARMBOOT,&transport)||fixture.count!=2U||
	   fixture.calls[1][2]!=0x56U){
		log_error("warm boot legacy fallback flags were %#llx, expected 0x56",
			(unsigned long long)fixture.calls[1][2]);
		success=false;
	}
	qcom_scm_boot_reset(&fixture,0);
	if(qcom_scm_set_boot_addr_state_with_transport(&scm,entry,0x10U,
	   QCOM_SCM_BOOT_MC_FLAG_COLDBOOT,&transport)!=EINVAL||fixture.count){
		log_error("out-of-range CPU mask was not rejected before firmware");
		success=false;
	}
	qcom_scm_boot_reset(&fixture,0);
	fixture.statuses[0]=QCOM_SCM_ERROR;
	if(qcom_scm_set_boot_addr_state_with_transport(&scm,entry,0xfU,
	   QCOM_SCM_BOOT_MC_FLAG_COLDBOOT,&transport)!=EIO||fixture.count!=1U){
		log_error("a failed multi-cpu call incorrectly used legacy fallback");
		success=false;
	}
	if(qcom_scm_set_boot_addr_state_with_transport(NULL,entry,0xfU,
	   QCOM_SCM_BOOT_MC_FLAG_COLDBOOT,NULL)!=EINVAL||
	   qcom_scm_set_boot_addr_state_with_transport(&scm,entry,0xfU,0,NULL)!=EINVAL){
		log_error("invalid boot-address arguments were accepted");
		success=false;
	}
	return check(success,"legacy fallback uses the Linux CPU bit masks");
}

static int qcom_scm_boot_selftest(void){
	passed=failed=0;
	(void)qcom_scm_boot_mc_tests();
	(void)qcom_scm_boot_fallback_tests();
	log_info("Qualcomm SCM boot address self test: %u passed, %u failed",
		passed,failed);
	return failed?EIO:0;
}

REGISTER_DRIVER_SELFTEST(qcom_scm_boot,"qcom-scm-boot",
	"Qualcomm SCM cold and warm CPU boot address calls",
	qcom_scm_boot_selftest,SELFTEST_DEFAULT);
