/* SPDX-License-Identifier: LGPL-3.0-or-later */
#include<defines.h>
#include<errno.h>
#include<limits.h>
#include<kernel/core/irq.h>
#include<kernel/core/log.h>
#include<kernel/firmware/acpi-input.h>
#include<kernel/tests/selftest.h>
#include<platform.h>

#if defined(__aarch64__)
extern int arm_arch_timer_test_program(uint64_t,uint64_t*,uint64_t*,uint64_t*);
extern int arm64_arch_timer_select_acpi_test(bool,const struct acpi_timer_info*,unsigned*,bool*);
extern int acpi_gtdt_parse_test(uint8_t,const uint32_t[5]);

static int arm_arch_timer_selftest(void){
	const uint64_t deltas[]={0,1,INT32_MAX,(uint64_t)INT32_MAX+1,UINT32_MAX,UINT64_MAX};
	unsigned passed=0,failed=0;
	for(unsigned i=0;i<ARRAY_SIZE(deltas);i++){
		uint64_t before,programmed,after;
		int result=arm_arch_timer_test_program(deltas[i],&before,&programmed,&after);
		if(result==ENOTSUP)return result;
		uint64_t expected=MAX(MIN(deltas[i],(uint64_t)INT32_MAX),1);
		if(!result&&programmed>=before+expected&&programmed<=after+expected)passed++;
		else failed++,log_error("FAIL: ARM timer delta %llu programs a positive bounded interval",(unsigned long long)deltas[i]);
	}
	struct acpi_timer_info info={.gsiv={0,30,27,26,55}};
	unsigned irq=0;
	bool physical=false;
	bool ok=!arm64_arch_timer_select_acpi_test(true,&info,&irq,&physical)&&
		irq==55&&!physical;
	if(ok)passed++;else failed++,log_error("FAIL: VHE ACPI selects the EL2 virtual timer PPI");
	info.gsiv[4]=0;
	ok=!arm64_arch_timer_select_acpi_test(true,&info,&irq,&physical)&&
		irq==26&&physical;
	if(ok)passed++;else failed++,log_error("FAIL: VHE ACPI falls back to the EL2 physical timer PPI");
	info.gsiv[3]=0;
	ok=arm64_arch_timer_select_acpi_test(true,&info,&irq,&physical)==ENOENT;
	if(ok)passed++;else failed++,log_error("FAIL: VHE ACPI rejects a table without either host timer PPI");
	info.gsiv[2]=27;
	ok=!arm64_arch_timer_select_acpi_test(false,&info,&irq,&physical)&&
		irq==27&&!physical;
	if(ok)passed++;else failed++,log_error("FAIL: non-VHE ACPI keeps the EL1 virtual timer PPI");
	uint32_t vhe_only[]={0,0,0,26,55};
	ok=acpi_gtdt_parse_test(3,vhe_only)==0;
	if(ok)passed++;else failed++,log_error("FAIL: GTDT accepts a VHE-only host timer table");
	uint32_t physical_only[]={0,0,0,26,0};
	ok=acpi_gtdt_parse_test(3,physical_only)==0;
	if(ok)passed++;else failed++,log_error("FAIL: GTDT accepts a VHE physical-only host timer table");
	log_info("ARM timer delta self test done: %u passed, %u failed",passed,failed);
	return failed?EIO:0;
}

REGISTER_DRIVER_SELFTEST(arm_arch_timer,"arm-arch-timer","ARM timer signed TVAL deltas",arm_arch_timer_selftest,SELFTEST_ALLOW_ENOTSUP);
#endif
