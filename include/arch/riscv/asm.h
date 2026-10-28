#ifndef _RISCV_ASM_H
#define _RISCV_ASM_H
#define RISCV_SCAUSE_INTR (1UL<<(__riscv_xlen-1))
#define RISCV_SCAUSE_MASK ((1UL<<(__riscv_xlen-1))-1)
#define RISCV_TRAP_FRAME_SIZE 320
#if defined(__riscv_xlen)&&__riscv_xlen==64
#define RISCV_STORE sd
#define RISCV_LOAD ld
#else
#define RISCV_STORE sw
#define RISCV_LOAD lw
#endif
#ifndef _ASM_FILE
#include<defines.h>
#include<platform.h>
extern void arm_disable_irq(void);
extern void cpu_send(void);
extern void cpu_wait(void);
#endif
#endif
