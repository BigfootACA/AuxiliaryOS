
#define TAG "spin-table"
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
#include<kernel/mm/mmio.h>
#include<kernel/task/task.h>
#include<kernel/mm/cache.h>
#include<kernel/core/kernel.h>
#include<kernel/core/sections.h>
#include<kernel/core/initdata.h>
#include<kernel/mm/memory.h>
#include<kernel/soc/cpu.h>
#include"spin-table.h"

int spin_table_release(const spin_table_release_ops*ops,uintn_t entry){
	if(unlikely(!ops||!ops->write||!ops->sync||!ops->wake))return EINVAL;
	ops->write(ops->context,entry);
	ops->sync(ops->context);
	/* Every CPU waits in wfe until an event is broadcast. */
	ops->wake(ops->context);
	return 0;
}

static void spin_table_write(void*context,uintn_t entry){
	mmio_writen(context,entry);
}

static void spin_table_sync(void*context){
	cache_inv_data(context,sizeof(uintn_t));
	mem_barrier();
}

static void spin_table_wake(void*context){
	(void)context;
	cpu_send();
}

static int spin_table_cpu_ops_on(cpu*c){
	const spin_table_release_ops ops={
		.write=spin_table_write,.sync=spin_table_sync,.wake=spin_table_wake,
	};
	int r;
	uintn_t addr=0,entry,virt;
	memory_map_flags flags={.num=MEM_FLAG_RW};
	if((r=of_read_un(&c->of,"cpu-release-addr",&addr))<0)e_log_warn(
		ENOTSUP,"get cpu-release-addr for CPU %"FMT_UN" failed: %s",
		c->index,fdt_strerror(r)
	);
	entry=mm_virt_to_phys((uintn_t)secondary_cpu_entry);
	if(unlikely(entry==UINTN_MAX))RET(ENOEXEC);
	virt=mm_map_kernel_phy_mem(addr,sizeof(entry),MEM_MMIO,flags);
	if(unlikely(virt==0))RET(EFAULT);
	spin_table_release_ops local=ops;
	local.context=(void*)virt;
	return spin_table_release(&local,entry);
}

REGISTER_CPU_OPS(spin_table){
	.name     = "spin-table",
	.cpu_on   = spin_table_cpu_ops_on,
};
