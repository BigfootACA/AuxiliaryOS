#ifndef _RISCV_SHARED_CONTEXT_H
#define _RISCV_SHARED_CONTEXT_H
#define CTX_OFF_RISCV 16
#if defined(__riscv_xlen)&&__riscv_xlen==64
#define RISCV_XLEN_BYTES 8
#else
#define RISCV_XLEN_BYTES 4
#endif
#define CTX_OFF_RISCV_X(n) (16+RISCV_XLEN_BYTES*(n))
#define CTX_OFF_RISCV_SP (16+RISCV_XLEN_BYTES*32)
#define CTX_OFF_RISCV_PC CTX_OFF_RISCV_SP
#ifndef _ASM_FILE
typedef struct cpu_context_riscv cpu_context_riscv;
typedef __UINTPTR_TYPE__ riscv_uintn_t;
struct cpu_context_riscv{riscv_uintn_t gregs[32];riscv_uintn_t sstatus,sepc,scause,stval,pc,sp;riscv_uintn_t fp[32];};
#define HAVE_cpu_context_riscv
#endif
#endif
