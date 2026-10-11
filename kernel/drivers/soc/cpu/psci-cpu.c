
#define TAG "psci"
#include<assert.h>
#include<defines.h>
#include<stdint.h>
#include<platform.h>
#include<errno.h>
#include<limits.h>
#include<libfdt.h>
#include<kernel/core/fdt.h>
#include<kernel/core/of.h>
#include<kernel/core/log.h>
#include<kernel/core/sections.h>
#include<kernel/core/initdata.h>
#include<kernel/mm/memory.h>
#include<kernel/task/task.h>
#include<kernel/core/driver.h>
#include<kernel/soc/firmware/psci.h>
#include<kernel/soc/cpu.h>

static int psci_cpu_ops_init(cpu*c cdecl_attr_unused){
	device*dev=device_find_by_driver_id("arm-psci");
	if(unlikely(!dev))RET(EPROBE_DEFER);
	if(dev->status==DEVICE_STARTED)RET(0);
	RET(driver_call_probe(dev));
}

static int psci_cpu_ops_on(cpu*c){
	psci_ctx*ctx;
	device*dev=device_find_by_driver_id("arm-psci");
	if(unlikely(!dev||dev->status!=DEVICE_STARTED))RET(EPROBE_DEFER);
	if(unlikely(!(ctx=dev->data)))RET(ENOTSUP);
	uintn_t entry=mm_virt_to_phys((uintn_t)secondary_cpu_entry);
	if(unlikely(entry==UINTN_MAX))RET(ENOEXEC);
	psci_ret ret=psci_cpu_on(ctx,c->cpu_id,(void*)entry);
	if(unlikely(ret!=psci_ret_success))log_warn(
		"send psci boot cpu request to %"FMT_U64" failed: %s",
		c->cpu_id,psci_ret_to_string(ret,"unknown")
	);
	RET(psci_ret_to_errno(ret,ENOSYS));
}

static int psci_cpu_ops_off(cpu*c){
	psci_ctx*ctx;
	device*dev=device_find_by_driver_id("arm-psci");
	if(unlikely(!dev||dev->status!=DEVICE_STARTED))RET(EPROBE_DEFER);
	if(unlikely(!(ctx=dev->data)))RET(ENOTSUP);
	psci_ret ret=psci_cpu_off(ctx,c->cpu_id);
	if(unlikely(ret!=psci_ret_success))log_warn(
		"send psci shutdown cpu request to %"FMT_U64" failed: %s",
		c->cpu_id,psci_ret_to_string(ret,"unknown")
	);
	RET(psci_ret_to_errno(ret,ENOSYS));
}

REGISTER_CPU_OPS(psci){
	.name     = "psci",
	.cpu_init = psci_cpu_ops_init,
	.cpu_on   = psci_cpu_ops_on,
	.cpu_off  = psci_cpu_ops_off,
};
