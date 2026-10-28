/* SPDX-License-Identifier: LGPL-3.0-or-later */
#include<stdint.h>
#include<platform.h>
#include<kernel/mm/tlb.h>
extern void arm_inv_tlb_el1(void);
void arch_flush_tlb_all(void){arm_inv_tlb_el1();}
void arch_flush_tlb_page(uintn_t address){arm_inv_tlb_page_el1(address);}
void arch_flush_tlb_after_map(uintn_t address){arch_flush_tlb_page(address);}
