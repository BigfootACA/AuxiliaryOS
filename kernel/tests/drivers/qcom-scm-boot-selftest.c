// SPDX-License-Identifier: GPL-2.0-only
#define TAG "qcom-scm-boot-test"
#include"../../drivers/soc/firmware/qcom-scm/scm-state.h"
#include<kernel/tests/selftest.h>
#include<errno.h>
#include<string.h>
#include<smccc.h>

typedef struct qcom_scm_boot_fixture{
	uint64_t calls[4][8];
	unsigned count;
	uint64_t statuses[4];
	uint64_t status;
}qcom_scm_boot_fixture;

static unsigned passed,failed;

static bool check(bool success,const char*description){
	if(success)passed++;
	else failed++,log_error("FAIL: %s",description);
	return success;
}

static uint64_t qcom_scm_boot_id(uint32_t service,uint32_t command){
	return ARM_SMCCC_CALL_VAL(ARM_SMCCC_FAST_CALL,ARM_SMCCC_SMC_64,
		ARM_SMCCC_OWNER_SIP,QCOM_SCM_SMC_FNID(service,command));
}

static void qcom_scm_boot_smc(void*context,const uint64_t args[8],uint64_t result[4]){
	qcom_scm_boot_fixture*fixture=context;
	unsigned index=fixture->count++;
	memzero(result,sizeof(uint64_t)*4U);
	if(index<ARRAY_SIZE(fixture->calls))memcpy(fixture->calls[index],args,sizeof(fixture->calls[index]));
	result[0]=index<ARRAY_SIZE(fixture->statuses)?fixture->statuses[index]:fixture->status;
}

static void qcom_scm_boot_reset(qcom_scm_boot_fixture*fixture,uint64_t status){
	memzero(fixture->calls,sizeof(fixture->calls));
	memzero(fixture->statuses,sizeof(fixture->statuses));
	fixture->count=0,fixture->status=status;
}

static bool qcom_scm_boot_mc_tests(void){
	qcom_scm_state scm={.convention=QCOM_SCM_CONVENTION_ARM_64};
	qcom_scm_boot_fixture fixture={0};
	qcom_scm_test_transport transport={
		.context=&fixture,.smc=qcom_scm_boot_smc,
	};
	const uint64_t entry=0x40080000U;
	bool success=true;
	qcom_scm_boot_reset(&fixture,0);
	if(qcom_scm_set_boot_addr_state_with_transport(&scm,entry,0xfU,
	   QCOM_SCM_BOOT_MC_FLAG_COLDBOOT,&transport)||fixture.count!=1U||
	   fixture.calls[0][0]!=qcom_scm_boot_id(QCOM_SCM_SVC_BOOT,QCOM_SCM_BOOT_SET_ADDR_MC)||
	   fixture.calls[0][1]!=QCOM_SCM_ARGS(6)||fixture.calls[0][2]!=entry||
	   fixture.calls[0][3]!=UINT64_MAX||fixture.calls[0][4]!=UINT64_MAX||
	   fixture.calls[0][5]!=UINT64_MAX||fixture.calls[0][6]!=UINT64_MAX||
	   fixture.calls[0][7]!=QCOM_SCM_BOOT_MC_FLAG_COLDBOOT){
		log_error("multi-cpu cold boot arguments do not match Linux");
		success=false;
	}
	qcom_scm_boot_reset(&fixture,0);
	if(qcom_scm_set_boot_addr_state_with_transport(&scm,entry,0xfU,
	   QCOM_SCM_BOOT_MC_FLAG_WARMBOOT,&transport)||fixture.count!=1U||
	   fixture.calls[0][7]!=QCOM_SCM_BOOT_MC_FLAG_WARMBOOT){
		log_error("multi-cpu warm boot flags are wrong");
		success=false;
	}
	return check(success,"SET_ADDR_MC covers every affinity level and both boot kinds");
}

static bool qcom_scm_boot_fallback_tests(void){
	qcom_scm_state scm={.convention=QCOM_SCM_CONVENTION_ARM_64};
	qcom_scm_boot_fixture fixture={0};
	qcom_scm_test_transport transport={
		.context=&fixture,.smc=qcom_scm_boot_smc,
	};
	const uint64_t entry=0x40080000U;
	bool success=true;
	qcom_scm_boot_reset(&fixture,QCOM_SCM_EOPNOTSUPP);
	fixture.statuses[0]=QCOM_SCM_EOPNOTSUPP;
	fixture.statuses[1]=0;
	if(qcom_scm_set_boot_addr_state_with_transport(&scm,entry,0xfU,
	   QCOM_SCM_BOOT_MC_FLAG_COLDBOOT,&transport)||fixture.count!=2U||
	   fixture.calls[1][0]!=qcom_scm_boot_id(QCOM_SCM_SVC_BOOT,QCOM_SCM_BOOT_SET_ADDR)||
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
