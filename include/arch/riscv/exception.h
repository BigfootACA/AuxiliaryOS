#ifndef _RISCV_EXCEPTION_H
#define _RISCV_EXCEPTION_H
#include<kernel/task/context.h>
extern void arch_exception_handler(cpu_context*);
extern void arch_irq_handler(cpu_context*);
extern void arch_timer_irq_init(void);
extern void arch_irq_init(void);
#endif
