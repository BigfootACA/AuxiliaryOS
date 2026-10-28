#ifndef _RISCV_TLB_H
#define _RISCV_TLB_H
#include<stdint.h>
#include<defines.h>
extern void arch_flush_tlb_all(void);
extern void arch_flush_tlb_page(uintn_t address);
extern void arch_flush_tlb_after_map(uintn_t address);
extern void riscv_tlb_ipi(void);
#endif
