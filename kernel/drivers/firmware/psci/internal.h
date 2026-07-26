#ifndef _PSCI_INTERNAL_H
#define _PSCI_INTERNAL_H
#include<assert.h>
#include<defines.h>
#include<stdint.h>
#include<stdbool.h>
#include<platform.h>
#include<errno.h>
#include<limits.h>
#include<libfdt.h>
#include<kernel/kernel.h>
#include<kernel/fdt.h>
#include<kernel/of.h>
#include<kernel/log.h>
#include<kernel/sections.h>
#include<kernel/initdata.h>
#include<kernel/reboot.h>
#include<kernel/memory.h>
#include<kernel/task.h>
#include<kernel/driver.h>
#include<kernel/driver/psci.h>
#include<kernel/driver/cpu.h>
#include<call.h>
#include<smccc.h>

typedef struct psci_version psci_version;

struct psci_version{
	char*ver_str;
	uint32_t version;
	int(*init)(psci_ctx*data);
};

struct psci_ctx{
	device*dev;
	struct{
		uint32_t cpu_suspend;
		uint32_t cpu_on;
		uint32_t cpu_off;
		uint32_t migrate;
	}func_ids;
	arm_call_method method;
	const psci_version*version;
	uint32_t real_version;
	bool feat_sys_reset2;
	bool feat_sys_suspend;
	bool feat_cpu_suspend;
};

extern const psci_version psci_0_1;
extern const psci_version psci_0_2;
extern const psci_version psci_1_0;
#endif
