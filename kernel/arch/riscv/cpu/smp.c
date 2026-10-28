#include<defines.h>
#include<errno.h>
#include<stdint.h>
#include<stddef.h>
#include<stdbool.h>
#include<call.h>
#include<kernel/core/initdata.h>
#include<kernel/core/kernel.h>
#include<kernel/mm/memory.h>
#include<kernel/soc/cpu.h>

extern void secondary_cpu_entry(void);

static int sbi_cpu_on(cpu*processor){
	riscv_sbi_call call={
		.eid=RISCV_SBI_EXT_HSM,
		.a0=processor->cpu_id,
		.a1=mm_virt_to_phys((uintn_t)secondary_cpu_entry),
		.a2=mm_virt_to_phys((uintn_t)processor),
	};
	call=arch_sbi_call(call);
	return call.error==RISCV_SBI_SUCCESS?0:EIO;
}

REGISTER_CPU_OPS(riscv_sbi){
	.name="riscv-sbi",
	.cpu_on=sbi_cpu_on,
};
