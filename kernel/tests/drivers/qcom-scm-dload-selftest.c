/* SPDX-License-Identifier: GPL-2.0-only */
#define TAG "qcom-scm-dload-test"
#include"../../drivers/soc/firmware/qcom-scm/scm-state.h"
#include<kernel/tests/selftest.h>
#include<errno.h>
#include<string.h>
#include<smccc.h>

typedef struct qcom_scm_dload_fixture{
	qcom_scm_test_transport transport;
	uint64_t calls[8][8];
	uint32_t tcsr;
	unsigned count;
	int sdi_error;
}qcom_scm_dload_fixture;

static unsigned passed,failed;

static bool check(bool success,const char*description){
	if(success)passed++;
	else failed++,log_error("FAIL: %s",description);
	return success;
}

static uint64_t qcom_scm_dload_smc_id(uint32_t service,uint32_t command){
	return ARM_SMCCC_CALL_VAL(ARM_SMCCC_FAST_CALL,ARM_SMCCC_SMC_64,
		ARM_SMCCC_OWNER_SIP,QCOM_SCM_SMC_FNID(service,command));
}

static void qcom_scm_dload_smc(void*context,const uint64_t args[8],uint64_t result[4]){
	qcom_scm_dload_fixture*fixture=context;
	unsigned index=fixture->count++;
	memzero(result,sizeof(uint64_t)*4U);
	if(index<ARRAY_SIZE(fixture->calls))memcpy(fixture->calls[index],args,sizeof(fixture->calls[index]));
	if(args[0]==qcom_scm_dload_smc_id(QCOM_SCM_SVC_IO,QCOM_SCM_IO_READ))
		result[1]=fixture->tcsr;
	else if(args[0]==qcom_scm_dload_smc_id(QCOM_SCM_SVC_IO,QCOM_SCM_IO_WRITE))
		fixture->tcsr=(uint32_t)args[3];
	else if((args[0]&0xffffU)==QCOM_SCM_SMC_FNID(QCOM_SCM_SVC_BOOT,QCOM_SCM_BOOT_SDI_CONFIG)){
		result[0]=args[0]==qcom_scm_dload_smc_id(QCOM_SCM_SVC_BOOT,QCOM_SCM_BOOT_SDI_CONFIG)?
			(uint64_t)(int64_t)fixture->sdi_error:(uint64_t)(int64_t)QCOM_SCM_ERROR;
		result[1]=1;
	}else if((args[0]&0xff00U)==QCOM_SCM_SVC_PWR<<8){
		result[1]=0xfeedU;
	}
}

static void qcom_scm_dload_fixture_reset(qcom_scm_dload_fixture*fixture,uint32_t tcsr){
	memzero(fixture->calls,sizeof(fixture->calls));
	fixture->tcsr=tcsr,fixture->count=0;
	fixture->transport=(qcom_scm_test_transport){
		.context=fixture,.smc=qcom_scm_dload_smc,
	};
}

static bool qcom_scm_dload_parse_tests(void){
	static const struct{
		const char*value;
		uint32_t mode;
	}cases[]={
		{"off",QCOM_SCM_DLOAD_NODUMP},
		{"0",QCOM_SCM_DLOAD_NODUMP},
		{"N",QCOM_SCM_DLOAD_NODUMP},
		{"full",QCOM_SCM_DLOAD_FULLDUMP},
		{"on",QCOM_SCM_DLOAD_FULLDUMP},
		{"1",QCOM_SCM_DLOAD_FULLDUMP},
		{"Y",QCOM_SCM_DLOAD_FULLDUMP},
		{"mini",QCOM_SCM_DLOAD_MINIDUMP},
		{"full,mini",QCOM_SCM_DLOAD_BOTHDUMP},
	};
	uint32_t mode;
	bool success=true;
	for(unsigned index=0;index<ARRAY_SIZE(cases);index++){
		mode=UINT32_MAX;
		if(qcom_scm_parse_download_mode(cases[index].value,&mode)||mode!=cases[index].mode){
			log_error("download mode value %s parsed as %u",cases[index].value,mode);
			success=false;
		}
	}
	if(qcom_scm_parse_download_mode("bogus",&mode)!=EINVAL||
		qcom_scm_parse_download_mode("",&mode)!=EINVAL||
		qcom_scm_parse_download_mode(NULL,&mode)!=EINVAL){
		log_error("invalid download mode values were accepted");
		success=false;
	}
	return check(success,"Linux download mode names and aliases");
}

static bool qcom_scm_dload_tcsr_tests(void){
	static const uint32_t modes[]={
		QCOM_SCM_DLOAD_NODUMP,QCOM_SCM_DLOAD_FULLDUMP,
		QCOM_SCM_DLOAD_MINIDUMP,QCOM_SCM_DLOAD_BOTHDUMP,
	};
	const uint64_t address=0x1fc19000U;
	qcom_scm_state scm={
		.dload_address=address,
		.convention=QCOM_SCM_CONVENTION_ARM_64,
	};
	qcom_scm_dload_fixture fixture={0};
	const uint32_t old=0x8000000fU;
	bool success=true;
	for(unsigned index=0;index<ARRAY_SIZE(modes);index++){
		uint32_t expected=(old&~QCOM_SCM_DLOAD_MASK)|(modes[index]<<4);
		qcom_scm_dload_fixture_reset(&fixture,old);
		if(qcom_scm_set_download_mode_state_with_transport(&scm,modes[index],&fixture.transport)||
			fixture.count!=2U||fixture.tcsr!=expected||
			fixture.calls[0][0]!=qcom_scm_dload_smc_id(QCOM_SCM_SVC_IO,QCOM_SCM_IO_READ)||
			fixture.calls[0][1]!=QCOM_SCM_ARGS(1)||fixture.calls[0][2]!=address||
			fixture.calls[1][0]!=qcom_scm_dload_smc_id(QCOM_SCM_SVC_IO,QCOM_SCM_IO_WRITE)||
			fixture.calls[1][1]!=QCOM_SCM_ARGS(2)||fixture.calls[1][2]!=address||
			fixture.calls[1][3]!=expected){
			log_error("TCSR mode %u wrote %#x, expected %#x",modes[index],fixture.tcsr,expected);
			success=false;
		}
	}
	return check(success,"TCSR read-modify-write for every mode without the BOOT service");
}

static bool qcom_scm_dload_fallback_tests(void){
	qcom_scm_state scm={
		.dload_service_available=true,
		.convention=QCOM_SCM_CONVENTION_ARM_64,
	};
	qcom_scm_dload_fixture fixture={0};
	bool success=true;
	qcom_scm_dload_fixture_reset(&fixture,0);
	if(qcom_scm_set_download_mode_state_with_transport(&scm,QCOM_SCM_DLOAD_MINIDUMP,&fixture.transport)||
		fixture.count!=1U||
		fixture.calls[0][0]!=qcom_scm_dload_smc_id(QCOM_SCM_SVC_BOOT,QCOM_SCM_BOOT_SET_DLOAD_MODE)||
		fixture.calls[0][1]!=QCOM_SCM_ARGS(2)||
		fixture.calls[0][2]!=QCOM_SCM_BOOT_SET_DLOAD_MODE||
		fixture.calls[0][3]!=QCOM_SCM_BOOT_SET_DLOAD_MODE){
		log_error("BOOT_SET_DLOAD_MODE used the wrong arguments");
		success=false;
	}
	qcom_scm_dload_fixture_reset(&fixture,0);
	if(qcom_scm_set_download_mode_state_with_transport(&scm,QCOM_SCM_DLOAD_NODUMP,&fixture.transport)||
		fixture.count!=1U||fixture.calls[0][2]!=QCOM_SCM_BOOT_SET_DLOAD_MODE||
		fixture.calls[0][3]!=0U){
		log_error("BOOT_SET_DLOAD_MODE did not clear the mode");
		success=false;
	}
	return check(success,"BOOT_SET_DLOAD_MODE arguments match Linux");
}

static bool qcom_scm_dload_absent_tests(void){
	qcom_scm_state scm={.convention=QCOM_SCM_CONVENTION_ARM_64};
	qcom_scm_dload_fixture fixture={0};
	bool success=true;
	qcom_scm_dload_fixture_reset(&fixture,0);
	if(qcom_scm_set_download_mode_state_with_transport(&scm,QCOM_SCM_DLOAD_NODUMP,&fixture.transport)||
		fixture.count){
		log_error("disabling without a mechanism touched firmware");
		success=false;
	}
	qcom_scm_dload_fixture_reset(&fixture,0);
	if(qcom_scm_set_download_mode_state_with_transport(&scm,QCOM_SCM_DLOAD_BOTHDUMP,&fixture.transport)||
		fixture.count){
		log_error("enabling without a mechanism did not succeed");
		success=false;
	}
	if(qcom_scm_set_download_mode_state_with_transport(NULL,QCOM_SCM_DLOAD_NODUMP,NULL)!=EINVAL)
		success=false;
	if(qcom_scm_download_mode!=QCOM_SCM_DLOAD_FULLDUMP){
		log_error("download mode defaulted to %u",qcom_scm_download_mode);
		success=false;
	}
	return check(success,"default is full and an absent mechanism is a no-op");
}

static bool qcom_scm_dload_notifier_tests(void){
	const uint64_t address=0x1fc19000U;
	qcom_scm_state scm={
		.dload_address=address,
		.convention=QCOM_SCM_CONVENTION_ARM_64,
	};
	qcom_scm_dload_fixture fixture={0};
	bool success=true;
	qcom_scm_download_mode=QCOM_SCM_DLOAD_MINIDUMP;
	qcom_scm_dload_fixture_reset(&fixture,0x8000000fU);
	qcom_scm_panic_state(&scm,&fixture.transport);
	if(fixture.count!=2U||fixture.tcsr!=0x8000002fU){
		log_error("panic did not re-assert minidump: count %u tcsr %#x",fixture.count,fixture.tcsr);
		success=false;
	}
	qcom_scm_dload_fixture_reset(&fixture,0x8000003fU);
	qcom_scm_shutdown_state(&scm,&fixture.transport);
	if(fixture.count!=3U||fixture.tcsr!=0x8000000fU||
		fixture.calls[2][0]!=qcom_scm_dload_smc_id(QCOM_SCM_SVC_BOOT,QCOM_SCM_BOOT_SDI_CONFIG)||
		fixture.calls[2][2]!=1U||fixture.calls[2][3]!=0U){
		log_error("shutdown did not clear both dump bits: count %u tcsr %#x",fixture.count,fixture.tcsr);
		success=false;
	}
	qcom_scm_download_mode=QCOM_SCM_DLOAD_NODUMP;
	return check(success,"panic re-asserts and clean shutdown clears the mode");
}

static int qcom_scm_dload_selftest(void){
	passed=failed=0;
	(void)qcom_scm_dload_parse_tests();
	(void)qcom_scm_dload_tcsr_tests();
	(void)qcom_scm_dload_fallback_tests();
	(void)qcom_scm_dload_absent_tests();
	(void)qcom_scm_dload_notifier_tests();
	qcom_scm_state scm={.convention=QCOM_SCM_CONVENTION_ARM_64};
	qcom_scm_dload_fixture fixture={0};
	qcom_scm_dload_fixture_reset(&fixture,0);
	check(!qcom_scm_disable_sdi_state_with_transport(&scm,&fixture.transport)&&
		fixture.count==1&&fixture.calls[0][1]==QCOM_SCM_ARGS(2)&&
		fixture.calls[0][2]==1&&fixture.calls[0][3]==0,
		"disable secure watchdog debug through the atomic SDI firmware ABI");
	fixture.sdi_error=QCOM_SCM_ERROR;
	check(qcom_scm_disable_sdi_state_with_transport(&scm,&fixture.transport)==EIO,
		"propagate a rejected SDI disable request");
	qcom_scm_dload_fixture_reset(&fixture,0);
	check(!qcom_scm_power_call_state_with_transport(&scm,QCOM_SCM_PWR_DISABLE_PMIC_ARBITER,&fixture.transport)&&
		fixture.count==1&&fixture.calls[0][0]==qcom_scm_dload_smc_id(QCOM_SCM_SVC_PWR,QCOM_SCM_PWR_DISABLE_PMIC_ARBITER)&&
		fixture.calls[0][1]==QCOM_SCM_ARGS(1)&&!fixture.calls[0][2],
		"atomic PMIC arbiter shutdown uses transport status without a result payload");
	log_info("Qualcomm SCM download mode self test: %u passed, %u failed",
		passed,failed);
	return failed?EIO:0;
}

REGISTER_DRIVER_SELFTEST(qcom_scm_dload,"qcom-scm-dload",
	"Qualcomm SCM download mode selection and notifier behavior",
	qcom_scm_dload_selftest,SELFTEST_DEFAULT);
