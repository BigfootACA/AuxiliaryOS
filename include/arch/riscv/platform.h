#ifndef _RISCV_PLATFORM_H
#define _RISCV_PLATFORM_H
#include<defines.h>
#include<stdint.h>
#define ARCH_ELF_MACHINE 243
#ifndef ARCH_TASK_STACK_ALIGN
#endif
#define ARCH_TASK_STACK_ALIGN ((sizeof(uintn_t)==8)?16:4)
extern void arm_inv_tlb_el1(void);
extern void arm_inv_tlb_page_el1(uintn_t virt);
extern uintn_t arm_read_daif(void);
extern uint64_t arm_read_cntfrq(void);
extern uint64_t arm_read_cntpct(void);
extern void arm_write_daif(uintn_t);
extern void arm_disable_irq(void);
extern void arm_enable_irq(void);
extern void arm_enable_exceptions(void);
extern void arm_disable_exceptions(void);
extern void arm_write_tpidr_kernel(uintn_t);
extern uintn_t arm_read_tpidr_kernel(void);
extern void cpu_send(void);
extern void cpu_wait(void);
#define RISCV_SSTATUS_SIE (1UL<<1)
#define RISCV_SSTATUS_SPIE (1UL<<5)
#define RISCV_SSTATUS_SPP (1UL<<8)
#define RISCV_SSTATUS_SIE (1UL<<1)
#define RISCV_SIE_SSIE (1UL<<1)
#define RISCV_SIE_STIE (1UL<<5)
#define RISCV_SIE_SEIE (1UL<<9)
#define RISCV_SIP_SSIP (1UL<<1)
#define RISCV_SATP_MODE_SV32 1
#define RISCV_SATP_MODE_SV39 8
#define RISCV_SATP_MODE_SV48 9
#define RISCV_PTE_V 1
#define RISCV_PTE_R 2
#define RISCV_PTE_W 4
#define RISCV_PTE_X 8
#define RISCV_PTE_U 16
#define RISCV_PTE_G 32
#define RISCV_PTE_A 64
#define RISCV_PTE_D 128
header_func void cpu_relax(void){asm volatile(".4byte 0x0100000f":::"memory");}
header_func void mem_barrier(void){asm volatile("fence rw,rw":::"memory");}
header_func void cpu_wait_interrupt(void){asm volatile("wfi");}
#endif
