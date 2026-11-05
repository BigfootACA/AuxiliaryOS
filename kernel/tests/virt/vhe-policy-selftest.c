/* SPDX-License-Identifier: LGPL-3.0-or-later */

#define TAG "virt-vhe-policy-test"
#include<arch/arm64/hyp.h>
#include<kernel/core/log.h>
#include<kernel/tests/selftest.h>
#include<errno.h>
#include<stdint.h>

static unsigned passed,failed;

static bool check(bool success,const char*description){
	if(success)passed++;
	else failed++,log_error("FAIL: %s",description);
	return success;
}

static void host_policy_cases(void){
	#define E2H0(_value) (((uint64_t)(_value)&15)<<24)
	#define VH(_value) (((uint64_t)(_value)&15)<<8)
	uint64_t both=ARM64_HYP_HOST_E2H0|ARM64_HYP_HOST_VHE;
	check(arm64_hyp_host_flags(E2H0(0xf),VH(1))==both,
		"virtual E2H0=0b1111 requires E2H initialization and VHE");
	check(arm64_hyp_host_flags(E2H0(0xe),VH(1))==both,
		"virtual E2H0=0b1110 requires E2H initialization and VHE");
	check(arm64_hyp_host_flags(E2H0(0xf),VH(0))==both,
		"absent E2H0 selects VHE even if the virtual VH field disagrees");
	check(arm64_hyp_host_flags(E2H0(0xe),VH(2))==both,
		"E2H0=0b1110 selects VHE before the virtual VH field");
	check(arm64_hyp_host_flags(E2H0(0x8),VH(0))==0,
		"a reserved virtual E2H0 encoding does not force VHE");
	check(arm64_hyp_host_flags(E2H0(0),VH(1))==ARM64_HYP_HOST_VHE,
		"virtual VH=1 selects VHE when E2H0 is programmable");
	check(arm64_hyp_host_flags(E2H0(0),VH(0))==0,
		"virtual VH=0 leaves the host in nVHE when E2H0 is programmable");
	check(arm64_hyp_host_flags(E2H0(0),VH(2))==0,
		"a reserved virtual VH encoding is not treated as VHE");
	#undef E2H0
	#undef VH
}

static int run_test(void){
	passed=failed=0;
	host_policy_cases();
	log_info("VHE host policy self test done: %u passed, %u failed",
		passed,failed);
	return failed?EIO:0;
}

REGISTER_DRIVER_SELFTEST(virt_vhe_policy,"virt-vhe-policy",
	"early VHE host policy",run_test,0);
