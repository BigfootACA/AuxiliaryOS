/* SPDX-License-Identifier: LGPL-3.0-or-later */
#define TAG "riscv-user-return-test"
#include<defines.h>
#include<errno.h>
#include<stdint.h>
#include<kernel/task/context.h>
#include<kernel/core/log.h>
#include<kernel/tests/selftest.h>

extern void arch_enter_user(uintn_t entry,uintn_t stack);
extern void arch_user_return(cpu_context*context);

static bool ordered(void*function){
	const uint16_t*code=function;
	int mask=-1,sscratch=-1,sepc=-1;
	for(unsigned int i=0;i<24;i++){
		uint32_t instruction=code[i]|((uint32_t)code[i+1]<<16);
		if(mask<0&&instruction==UINT32_C(0x10017073))mask=(int)i;
		if(sscratch<0&&instruction==UINT32_C(0x14011073))sscratch=(int)i;
		if(sepc<0&&(instruction==UINT32_C(0x14129073)||
			instruction==UINT32_C(0x14151073)))sepc=(int)i;
	}
	return mask>=0&&sscratch>mask&&sepc>mask;
}

static int run(void){
	bool enter=ordered((void*)arch_enter_user);
	bool restore=ordered((void*)arch_user_return);
	if(!enter)log_error("FAIL: arch_enter_user masks SIE before CSR frame setup");
	else log_info("PASS: arch_enter_user masks SIE before CSR frame setup");
	if(!restore)log_error("FAIL: arch_user_return masks SIE before CSR frame setup");
	else log_info("PASS: arch_user_return masks SIE before CSR frame setup");
	return enter&&restore?0:EIO;
}

REGISTER_DRIVER_SELFTEST(riscv_user_return,"riscv-user-return",
	"RISC-V user return masks interrupts before constructing the frame",run,
	SELFTEST_DEFAULT);
