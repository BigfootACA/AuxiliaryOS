// SPDX-License-Identifier: LGPL-3.0-or-later
#include"../../drivers/soc/devfreq/qcom-icc-bwmon/bwmon.h"
#include<errno.h>
#include<stdlib.h>
#include<string.h>
#include<kernel/mm/mmio.h>
#include<kernel/tests/selftest.h>

#define TEST_REGS_SIZE 0x400U

static int qcom_icc_bwmon_selftest(void){
	static bool ran;
	static int result;
	uint8_t*regs=NULL;
	uint8_t*global=NULL;
	unsigned passed=0,failed=0;
	#define check(c,w) do{ \
		if(c){ \
			passed++; \
			log_debug("pass: %s",w); \
		}else{ \
			failed++; \
			log_error("FAIL: %s",w); \
		} \
	}while(0)
	if(ran)return result;
	ran=true;
	regs=zalloc(TEST_REGS_SIZE);
	global=zalloc(TEST_REGS_SIZE);
	check(regs!=NULL&&global!=NULL,"allocate bandwidth monitor registers");
	if(regs&&global){
		/* v4: local enables in bits 4..7, with the global enable apart. */
		qcom_bwmon v4={.data=&msm8998_bwmon_data,.base=regs,.size=TEST_REGS_SIZE,
			.global_base=global,.global_size=TEST_REGS_SIZE};
		mmio_write32(regs+0x10cU,0xf0U);
		mmio_write32(regs+0x2a0U,1U);
		mmio_write32(global+0x10cU,1U);
		bwmon_stop(&v4);
		check(!(mmio_read32(regs+0x10cU)&0xf0U),"v4 stop clears all four zone interrupt enables");
		check(!mmio_read32(regs+0x2a0U),"v4 stop disables the monitor");
		check(!(mmio_read32(global+0x10cU)&1U),"v4 stop disables the global interrupt");
		/* v5: local enables in bits 0..3, no global gate. */
		qcom_bwmon v5={.data=&sc7280_llcc_bwmon_data,.base=regs,.size=TEST_REGS_SIZE};
		memset(regs,0,TEST_REGS_SIZE);
		mmio_write32(regs+0x00cU,0x0fU);
		mmio_write32(regs+0x010U,1U);
		bwmon_stop(&v5);
		check(!(mmio_read32(regs+0x00cU)&0x0fU),"v5 stop clears all four zone interrupt enables");
		check(!mmio_read32(regs+0x010U),"v5 stop disables the monitor");
	}
	free(regs);
	free(global);
	result=failed?EIO:0;
	log_info("=== Qualcomm bandwidth monitor self test: %u passed, %u failed ===",passed,failed);
	#undef check
	return result;
}

REGISTER_DRIVER_SELFTEST(qcom_icc_bwmon,"qcom-icc-bwmon","Qualcomm bandwidth monitor self test",qcom_icc_bwmon_selftest,SELFTEST_DEFAULT);
