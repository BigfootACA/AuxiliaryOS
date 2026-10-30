#ifndef _KERNEL_CONTEXT_H
#define _KERNEL_CONTEXT_H
#include<defines.h>
#include<limits.h>
#include<stdint.h>
#include<stddef.h>
#include<context.h>
#ifndef ARCH_TASK_STACK_ALIGN
#define ARCH_TASK_STACK_ALIGN ((sizeof(uintn_t)==8)?16:4)
#endif
#ifdef __cplusplus
extern "C"{
#endif
typedef enum cpu_architecture cpu_architecture;
typedef struct cpu_context cpu_context;
#if defined(UINTN_MAX)
enum cpu_architecture{
	ARCH_NONE   = 0x00,
	ARCH_X86    = 0x01,
	ARCH_X86_64 = 0x02,
	ARCH_ARM    = 0x03,
	ARCH_ARM64  = 0x04,
	ARCH_RISCV32 = 0x05,
	ARCH_RISCV64 = 0x06,
	ARCH_MAX = UINTN_MAX,
};
#define HAVE_cpu_architecture
#endif
#if defined(HAVE_cpu_architecture)&&defined(HAVE_uint64_t)
struct cpu_context{
	uint64_t arch;
	uint64_t size;
	union{
		char _pad[PAGE_SIZE/2-16];
		#if defined(HAVE_cpu_context_arm)
		cpu_context_arm arm;
		#endif
		#if defined(HAVE_cpu_context_aarch64)
		cpu_context_aarch64 arm64;
		#endif
		#if defined(HAVE_cpu_context_x86_64)
		cpu_context_x86_64 x86_64;
		#endif
		#if defined(HAVE_cpu_context_riscv)
		cpu_context_riscv riscv;
		#endif
	};
};
_Static_assert(sizeof(cpu_context)==PAGE_SIZE/2,"cpu_context size mismatch");
/*
 * How much of a cpu_context the exception vector actually builds. The struct
 * is padded out to half a page so that it can hold any architecture's frame,
 * but only the header plus the live architecture's registers are meaningful.
 * Anything copying a trap frame must use this, not sizeof(cpu_context), or it
 * reads whatever sat above the frame on the kernel stack.
 */
#if defined(HAVE_cpu_context_aarch64)
#define CPU_CONTEXT_FRAME_SIZE (16+sizeof(cpu_context_aarch64))
#elif defined(HAVE_cpu_context_arm)
#define CPU_CONTEXT_FRAME_SIZE (16+sizeof(cpu_context_arm))
#elif defined(HAVE_cpu_context_x86_64)
#define CPU_CONTEXT_FRAME_SIZE (16+sizeof(cpu_context_x86_64))
#elif defined(HAVE_cpu_context_riscv)
#define CPU_CONTEXT_FRAME_SIZE (16+sizeof(cpu_context_riscv))
#else
#define CPU_CONTEXT_FRAME_SIZE sizeof(cpu_context)
#endif
#if defined(offsetof)&&defined(CTX_OFF_ARM64)&&defined(HAVE_cpu_context_aarch64)
// assembly reaches the register save area through the CTX_OFF_* macros
_Static_assert(offsetof(cpu_context,arm64)==CTX_OFF_ARM64,"cpu_context.arm64 offset mismatch");
#endif
#if defined(HAVE_cpu_context_x86_64)
_Static_assert(CPU_CONTEXT_FRAME_SIZE==X86_CONTEXT_FRAME_SIZE,"x86 frame size mismatch");
#define CHECK_X86_CONTEXT(_member,_offset) \
	_Static_assert(offsetof(cpu_context,x86_64._member)==(_offset),"x86 context offset mismatch")
CHECK_X86_CONTEXT(rbx,CTX_OFF_RBX);
CHECK_X86_CONTEXT(rbp,CTX_OFF_RBP);
CHECK_X86_CONTEXT(r12,CTX_OFF_R12);
CHECK_X86_CONTEXT(r13,CTX_OFF_R13);
CHECK_X86_CONTEXT(r14,CTX_OFF_R14);
CHECK_X86_CONTEXT(r15,CTX_OFF_R15);
CHECK_X86_CONTEXT(rsp,CTX_OFF_RSP);
CHECK_X86_CONTEXT(rip,CTX_OFF_RIP);
CHECK_X86_CONTEXT(rflags,CTX_OFF_RFLAGS);
CHECK_X86_CONTEXT(fx,CTX_OFF_FX);
#undef CHECK_X86_CONTEXT
#endif
#if defined(HAVE_cpu_context_riscv)
_Static_assert(offsetof(cpu_context,riscv.fregs)==CTX_OFF_RISCV_FP,"RISC-V FP offset");
_Static_assert(offsetof(cpu_context,riscv.fcsr)==CTX_OFF_RISCV_FCSR,"RISC-V FCSR offset");
_Static_assert(CPU_CONTEXT_FRAME_SIZE<=RISCV_CONTEXT_FRAME_SIZE,"RISC-V trap size");
#endif
#define HAVE_cpu_context
#endif
#ifdef __cplusplus
}
#endif
#endif
