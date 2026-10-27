#ifndef _RISCV_IRQFLAGS_H
#define _RISCV_IRQFLAGS_H
#include<defines.h>
#include<stdbool.h>
#include<stdint.h>
#include<platform.h>
header_func uintn_t arch_local_irq_save(void){uintn_t f=arm_read_daif();arm_disable_irq();return f;}
header_func void arch_local_irq_restore(uintn_t f){arm_write_daif(f);}
header_func void arch_local_irq_disable(void){arm_disable_irq();}
header_func void arch_local_irq_enable(void){arm_enable_irq();}
header_func bool arch_irqs_disabled(void){return (arm_read_daif()&RISCV_SSTATUS_SIE)==0;}
#endif
