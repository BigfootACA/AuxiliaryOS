#ifndef _KERNEL_CONTEXT_H
#define _KERNEL_CONTEXT_H
#include<defines.h>
#include<limits.h>
#include<stdint.h>
#include<stddef.h>
#include<context.h>
#ifndef ARCH_TASK_STACK_ALIGN
#define ARCH_TASK_STACK_ALIGN ((sizeof(uintn_t)==8)?16:8)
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
#else
#define CPU_CONTEXT_FRAME_SIZE sizeof(cpu_context)
#endif
#if defined(offsetof)&&defined(CTX_OFF_ARM64)&&defined(HAVE_cpu_context_aarch64)
// assembly reaches the register save area through the CTX_OFF_* macros
_Static_assert(offsetof(cpu_context,arm64)==CTX_OFF_ARM64,"cpu_context.arm64 offset mismatch");
#endif
#define HAVE_cpu_context
#endif
#ifdef __cplusplus
}
#endif
#endif
