#include<defines.h>
#include<errno.h>
#include<kernel/core/kernel.h>
#include<kernel/firmware/acpi-dt.h>
#include<kernel/task/task-api.h>
#include<kernel/time/timer.h>
#include<exception.h>
#include<platform.h>
#include<kernel/mm/memory.h>
#include<kernel/task/context.h>
#include<kernel/soc/cpu.h>
#include<kernel/tty/ns16550.h>
#include<call.h>
extern void arch_trap_vector(void);
extern volatile uintn_t boot_status;
void arch_early_setup(void){
	boot_status=0x7000;
	ns16550_register_mmio(0x10000000,10);
}
void arch_cpu_setup(void){arch_irq_init();arch_timer_irq_init();}
void arch_set_boot_status(uintn_t status){boot_status=status;}
uintn_t arm_read_daif(void){uintn_t s;asm volatile("csrr %0,sstatus":"=r"(s));return s;}
void arm_write_daif(uintn_t s){
	uintn_t v;
	/* A saved flags word carries no FP state; keep the rest of sstatus. */
	asm volatile("csrr %0,sstatus":"=r"(v));
	v=(v&~RISCV_SSTATUS_SIE)|(s&RISCV_SSTATUS_SIE)|(3UL<<13);
	asm volatile("csrw sstatus,%0"::"r"(v));
}
void arm_disable_irq(void){asm volatile("csrc sstatus,%0"::"r"((uintn_t)RISCV_SSTATUS_SIE));}
void arm_enable_irq(void){asm volatile("csrs sstatus,%0"::"r"((uintn_t)RISCV_SSTATUS_SIE));}
void cpu_disable_interrupt(void){arm_disable_irq();}
void cpu_enable_interrupt(void){arm_enable_irq();}
void arm_enable_exceptions(void){asm volatile("csrs sstatus,%0"::"r"((uintn_t)RISCV_SSTATUS_SIE));}
void arm_disable_exceptions(void){asm volatile("csrc sstatus,%0"::"r"((uintn_t)RISCV_SSTATUS_SIE));}
static uintn_t tpidr_kernel[ARRAYLEN(cpus_virt_map)];
void arm_write_tpidr_kernel(uintn_t v){tpidr_kernel[arch_get_cpu_pointer()->index]=v;}
uintn_t arm_read_tpidr_kernel(void){return tpidr_kernel[arch_get_cpu_pointer()->index];}

uint64_t arm_read_cntpct(void){uint64_t v;asm volatile("csrr %0,time":"=r"(v));return v;}
void cpu_send(void){
	asm volatile("fence rw,rw":::"memory");
	for(size_t index=0;index<ARRAYLEN(cpus_virt_map);index++){
		cpu*target=cpus_virt_map[index];
		if(!target||target==arch_get_cpu_pointer()||target->status!=CPU_RUNNING)continue;
		riscv_sbi_call call={.eid=RISCV_SBI_EXT_IPI,.a0=1,.a1=target->cpu_id};
		arch_sbi_call(call);
	}
}
void cpu_wait(void){asm volatile(".4byte 0x0100000f":::"memory");}
cpu*arch_get_cpu_pointer(void){cpu*current;asm volatile("mv %0,tp":"=r"(current));return current;}
void arch_set_cpu_pointer(cpu*c){asm volatile("mv tp,%0"::"r"(c):"memory");}
void arch_enable_exceptions(void){arm_enable_exceptions();}
void arch_disable_exceptions(void){arm_disable_exceptions();}
uintn_t cpu_get_number(void){
	extern uintn_t riscv_boot_hart;
	cpu*current=arch_get_cpu_pointer();
	return current?current->cpu_id:riscv_boot_hart;
}
uintn_t cpu_get_id(void){return 0;}
noreturn void cpu_freeze(void){for(;;)cpu_wait();}
#if defined(__riscv)
bool acpi_dt_is_compatible(const void*fdt,int node,const char*compatible){(void)fdt;(void)node;(void)compatible;return false;}
int acpi_dt_node_by_phandle(const void*fdt,uint32_t phandle){(void)fdt;(void)phandle;return -1;}
int acpi_dt_get_integer(const void*fdt,int node,const char*name,uint64_t*value){(void)fdt;(void)node;(void)name;(void)value;return -1;}
bool acpi_dt_compatible_contains(const void*fdt,int node,const char*fragment){(void)fdt;(void)node;(void)fragment;return false;}
int acpi_dt_get_reg(const void*fdt,int node,size_t index,uint64_t*base,uint64_t*size){(void)fdt;(void)node;(void)index;(void)base;(void)size;return -1;}
bool acpi_dt_described_serdev(const void*fdt,const char*compatible,acpi_dt_described_child*result){(void)fdt;(void)compatible;(void)result;return false;}
int acpi_dt_described_reference(const void*fdt,const acpi_dt_described_child*child,const char*property){(void)fdt;(void)child;(void)property;return -1;}
int acpi_dt_described_number(const void*blob,int node,const char*property,uint32_t*value){(void)blob;(void)node;(void)property;(void)value;return ENOENT;}
bool dsdt_device_name(char*name,const char*prefix,const char*shorter,size_t index){(void)name;(void)prefix;(void)shorter;(void)index;return false;}
#endif
void install_vectors(void){asm volatile("csrw stvec,%0"::"r"((uintn_t)arch_trap_vector):"memory");}
