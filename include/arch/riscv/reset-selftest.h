#ifndef _RISCV_RESET_SELFTEST_H
#define _RISCV_RESET_SELFTEST_H
#include<call.h>
#include<stdbool.h>
#include<stdint.h>
#include<kernel/core/fdt.h>
#include<kernel/core/reboot.h>

enum riscv_syscon_action{
	RISCV_SYSCON_POWEROFF,
	RISCV_SYSCON_REBOOT,
};

struct riscv_syscon_reset{
	void*base;
	uint64_t size;
	uint32_t offset,value,mask;
};

extern int riscv_reset_selftest_spec_version(void);
extern int riscv_reset_selftest_srst_reset_type(uint32_t*type);
extern int riscv_reset_selftest_syscon(enum riscv_syscon_action action,
	struct riscv_syscon_reset*out);
extern int riscv_reset_selftest_setup(fdt tree,const char*compatible,
	enum riscv_syscon_action action);
extern int riscv_reset_selftest_srst_probe(riscv_sbi_call spec,
	riscv_sbi_call probe);
extern int riscv_reset_selftest_mode(kern_reboot_mode mode,uint32_t*type);
#endif
