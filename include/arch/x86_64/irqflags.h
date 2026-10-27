/* SPDX-License-Identifier: LGPL-3.0-or-later */
#ifndef _X86_64_IRQFLAGS_H
#define _X86_64_IRQFLAGS_H
#include<defines.h>
#include<stdbool.h>
#include<stdint.h>
header_func uintn_t arch_local_save_flags(void){
	uintn_t flags;
	asm volatile("pushfq; popq %0":"=r"(flags)::"memory");
	return flags;
}
header_func void arch_local_irq_disable(void){asm volatile("cli":::"memory");}
header_func void arch_local_irq_enable(void){asm volatile("sti":::"memory");}
header_func uintn_t arch_local_irq_save(void){
	uintn_t flags=arch_local_save_flags();
	arch_local_irq_disable();
	return flags;
}
header_func void arch_local_irq_restore(uintn_t flags){
	if(flags&BIT(9))asm volatile("sti":::"memory");
	else arch_local_irq_disable();
}
header_func bool arch_irqs_disabled(void){return (arch_local_save_flags()&BIT(9))==0;}
#endif
