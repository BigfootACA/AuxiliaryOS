// SPDX-License-Identifier: GPL-2.0-only
#define TAG "ipa-test"
#include<defines.h>
#include<errno.h>
#include<stdint.h>
#include<string.h>
#include<kernel/core/log.h>
#include<kernel/tests/selftest.h>
#include"../../drivers/net/ipa/ipa-private.h"

static unsigned passed,failed;

static bool check(bool success,const char*description){
	if(success)passed++;
	else failed++,log_error("FAIL: %s",description);
	return success;
}

static int ipa_preparation_selftest(void){
	const char*name=NULL;
	uint64_t rate=0;
	uint32_t hardware_version=0;
	static uint32_t registers[0x7000/sizeof(uint32_t)];
	memzero(registers,sizeof(registers));
	passed=failed=0;
	check(!ipa_test_clock_profile(0x18,&name,&rate)&&
		!strcmp(name,"core_clk")&&rate==120000000,
		"select the IPA 5.5 core clock and 120 MHz preparation rate");
	check(!ipa_test_clock_profile(0x0d,&name,&rate)&&
		!strcmp(name,"ipa")&&rate==75000000,
		"retain the IPA 3.5.1 clock preparation contract");
	check(ipa_test_clock_profile(0x19,&name,&rate)==ENOTSUP&&
		ipa_test_clock_profile(0x18,NULL,&rate)==EINVAL,
		"reject unknown versions and missing clock profile outputs");
	registers[0x40/sizeof(uint32_t)]=0x50050000U;
	registers[0x44/sizeof(uint32_t)]=0x18U;
	registers[0x48/sizeof(uint32_t)]=0x20U;
	check(!ipa_test_configure(0x18,registers,sizeof(registers),&hardware_version)&&
		hardware_version==0x50050000U,
		"configure the supported IPA 5.5 register preparation contract");
	check(registers[0x48/sizeof(uint32_t)]==0x1a0U&&
		registers[0x70/sizeof(uint32_t)]==0U&&
		registers[0x74/sizeof(uint32_t)]==0x8cU&&
		registers[0x4a8/sizeof(uint32_t)]==0x100U,
		"apply IPA 5.5 completion, QSB and idle settings");
	registers[0x40/sizeof(uint32_t)]=0x50060000U;
	check(ipa_test_configure(0x18,registers,sizeof(registers),&hardware_version)==ENOTSUP,
		"reject a non-5.5 compatible register revision without claiming support");
	log_info("IPA preparation self test: %u passed, %u failed",passed,failed);
	return failed?EIO:0;
}

REGISTER_DRIVER_SELFTEST(ipa_preparation,"ipa-preparation",
	"IPA 5.5 clock, register and resource preparation",
	ipa_preparation_selftest,SELFTEST_DEFAULT);
