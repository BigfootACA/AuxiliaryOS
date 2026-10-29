/* SPDX-License-Identifier: GPL-2.0-only */
#define TAG "qcom-scm-dload-test"
#include"../../drivers/soc/firmware/qcom-scm/scm-state.h"
#include<kernel/tests/selftest.h>

static unsigned passed,failed;

static bool check(bool success,const char*description){
	if(success)passed++;
	else failed++,log_error("FAIL: %s",description);
	return success;
}

static int qcom_scm_dload_selftest(void){
	qcom_scm_state scm={0};
	uint32_t register_value=0x30U;
	passed=failed=0;
	scm.dload_address=(uintptr_t)&register_value;
	check(qcom_scm_set_download_mode_state(NULL,false)==EINVAL,
	      "reject a missing SCM state");
	check(qcom_scm_set_download_mode_state(&scm,false)==0,
	      "a fallback without an SCM call interface accepts disable");
	check(register_value==0x30U,
	      "the fallback leaves the secure download-mode register untouched");
	check(qcom_scm_set_download_mode_state(&scm,true)==ENOTSUP,
	      "the fallback reports enable as unsupported");
	check(register_value==0x30U,
	      "an unsupported enable does not touch the secure register");
	log_info("Qualcomm SCM download mode self test: %u passed, %u failed",
		 passed,failed);
	return failed?EIO:0;
}

REGISTER_DRIVER_SELFTEST(qcom_scm_dload,"qcom-scm-dload",
	"Qualcomm SCM download mode without an SCM call interface",
	qcom_scm_dload_selftest,SELFTEST_DEFAULT);
