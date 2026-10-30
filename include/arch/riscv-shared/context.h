#ifndef _RISCV_SHARED_CONTEXT_H
#define _RISCV_SHARED_CONTEXT_H
#define CTX_OFF_RISCV 16
#if defined(__riscv_xlen)&&__riscv_xlen==64
#define RISCV_XLEN_BYTES 8
#else
#define RISCV_XLEN_BYTES 4
#endif
#define CTX_OFF_RISCV_X(n) (16+RISCV_XLEN_BYTES*(n))
#define CTX_OFF_RISCV_SSTATUS (16+RISCV_XLEN_BYTES*32)
#define CTX_OFF_RISCV_SEPC (16+RISCV_XLEN_BYTES*33)
#define CTX_OFF_RISCV_SCAUSE (16+RISCV_XLEN_BYTES*34)
#define CTX_OFF_RISCV_STVAL (16+RISCV_XLEN_BYTES*35)
#define CTX_OFF_RISCV_PC (16+RISCV_XLEN_BYTES*(32+4))
#define CTX_OFF_RISCV_SP (16+RISCV_XLEN_BYTES*(32+5))
#define CTX_OFF_RISCV_SATP (16+RISCV_XLEN_BYTES*(32+6))
#define CTX_OFF_RISCV_FP ((16+RISCV_XLEN_BYTES*39+7)&~7)
#define CTX_OFF_RISCV_FCSR (CTX_OFF_RISCV_FP+256)
#define RISCV_CONTEXT_FRAME_SIZE ((CTX_OFF_RISCV_FCSR+4+15)&~15)
#ifndef _ASM_FILE
typedef struct cpu_context_riscv cpu_context_riscv;
typedef __UINTPTR_TYPE__ riscv_uintn_t;
struct cpu_context_riscv{
	riscv_uintn_t gregs[32];
	riscv_uintn_t sstatus,sepc,scause,stval,pc,sp,satp;
	uint64_t fregs[32] cdecl_attr(aligned(8));
	uint32_t fcsr;
};
#define HAVE_cpu_context_riscv
#endif
#endif
