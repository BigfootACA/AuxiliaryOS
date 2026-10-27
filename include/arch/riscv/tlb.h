#ifndef _RISCV_TLB_H
#define _RISCV_TLB_H
#include<stdint.h>
#include<defines.h>
extern void arch_flush_tlb_all(void);
extern void arch_flush_tlb_page(uintn_t address);
#endif
