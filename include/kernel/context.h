#ifndef _KERNEL_CONTEXT_H
#define _KERNEL_CONTEXT_H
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
#if defined(HAVE_cpu_architecture)&&defined(HAVE_uint64_t)&&defined(static_assert)
struct cpu_context{
	cpu_architecture arch:64;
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
static_assert(sizeof(cpu_context)==PAGE_SIZE/2,"cpu_context size mismatch");
#define HAVE_cpu_context
#endif
#ifdef __cplusplus
}
#endif
#endif
