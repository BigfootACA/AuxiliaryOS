#ifndef KERNEL_DRIVERS_SOC_FIRMWARE_PSCI_FIRMWARE_H
#define KERNEL_DRIVERS_SOC_FIRMWARE_PSCI_FIRMWARE_H
#include<assert.h>
#include<defines.h>
#include<stdint.h>
#include<stdbool.h>
#include<platform.h>
#include<errno.h>
#include<limits.h>
#include<libfdt.h>
#include<kernel/core/kernel.h>
#include<kernel/core/fdt.h>
#include<kernel/core/of.h>
#include<kernel/core/log.h>
#include<kernel/core/sections.h>
#include<kernel/core/initdata.h>
#include<kernel/core/reboot.h>
#include<kernel/mm/memory.h>
#include<kernel/task/task.h>
#include<kernel/core/driver.h>
#include<kernel/soc/firmware/psci.h>
#include<kernel/soc/cpu.h>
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
	device *domain_device;
};

extern int psci_domains_create(psci_ctx *ctx);

extern const psci_version psci_0_1;
extern const psci_version psci_0_2;
extern const psci_version psci_1_0;
#endif
