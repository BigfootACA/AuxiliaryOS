/* SPDX-License-Identifier: LGPL-3.0-or-later */
#include<defines.h>
#include<stdint.h>
#include<kernel/soc/cpu.h>
#include<platform.h>
cpu*arch_get_cpu_pointer(void){return (cpu*)arm_read_tpidr_kernel();}
void arch_set_cpu_pointer(cpu*c){arm_write_tpidr_kernel((uintn_t)c);}
void arch_enable_exceptions(void){arm_enable_exceptions();}
void arch_disable_exceptions(void){arm_disable_exceptions();}
