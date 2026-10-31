#ifndef _KERNEL_H
#define _KERNEL_H
#ifdef __cplusplus
extern "C"{
#endif
#if defined(__riscv)&&defined(__riscv_xlen)&&__riscv_xlen==32
/*
 * Sv32 has one 4 GiB address space and QEMU virt places RAM at 0x80000000.
 * Adding the usual 0x80000000 linear-map offset would wrap those physical
 * addresses, so RV32 uses an identity direct map up to the vmalloc window.
 * The kernel runs from the identity map and user space stays below RAM.
 */
#define VIRT_KERNEL_START UL(0xF0000000)
#define VIRT_KERNEL_END   UINTN_MAX
#define VIRT_KERNEL_SIZE  (VIRT_KERNEL_END-VIRT_KERNEL_START)
#define VIRT_VMALLOC_START UL(0xE0000000)
#define VIRT_VMALLOC_SIZE  SIZE_256MB
#define VIRT_VMALLOC_END   (VIRT_VMALLOC_START+VIRT_VMALLOC_SIZE)
#define VIRT_MEMORY_START UL(0x00000000)
#define VIRT_MEMORY_END   VIRT_VMALLOC_START
#define VIRT_MEMORY_SIZE  (VIRT_MEMORY_END-VIRT_MEMORY_START)
#elif __SIZEOF_POINTER__ == 4
#define VIRT_KERNEL_START UL(0xF0000000)
#define VIRT_KERNEL_END   UINTN_MAX
#define VIRT_KERNEL_SIZE  (VIRT_KERNEL_END-VIRT_KERNEL_START)
#define VIRT_VMALLOC_START UL(0xE0000000)
#define VIRT_VMALLOC_SIZE  SIZE_256MB
#define VIRT_VMALLOC_END   (VIRT_VMALLOC_START+VIRT_VMALLOC_SIZE)
#define VIRT_MEMORY_START UL(0x80000000)
#define VIRT_MEMORY_END   UL(0xE0000000)
#define VIRT_MEMORY_SIZE  (VIRT_MEMORY_END-VIRT_MEMORY_START)
#elif defined(__x86_64__)
#define VIRT_KERNEL_START UL(0xFFFFFFFF80000000)
#define VIRT_KERNEL_SIZE  SIZE_1GB
#define VIRT_KERNEL_END   (VIRT_KERNEL_START+VIRT_KERNEL_SIZE)
#define VIRT_VMALLOC_START UL(0xFFFFC00000000000)
#define VIRT_VMALLOC_SIZE  SIZE_512GB
#define VIRT_VMALLOC_END   (VIRT_VMALLOC_START+VIRT_VMALLOC_SIZE)
#define VIRT_MEMORY_START UL(0xFFFF800000000000)
#define VIRT_MEMORY_END   VIRT_VMALLOC_START
#define VIRT_MEMORY_SIZE  (VIRT_MEMORY_END-VIRT_MEMORY_START)
#elif defined(__riscv)&&defined(__riscv_xlen)&&__riscv_xlen==64
/*
 * Sv39 splits the address space into two 256 GiB halves. Keep the vmalloc
 * and linear windows canonical and inside the upper half, with the direct
 * map well clear of both the vmalloc window and the top of the space.
 */
#define VIRT_VMALLOC_START UL(0xFFFFFFC000000000)
#define VIRT_VMALLOC_SIZE  SIZE_32GB
#define VIRT_VMALLOC_END   (VIRT_VMALLOC_START+VIRT_VMALLOC_SIZE)
#define VIRT_MEMORY_START UL(0xFFFFFFD600000000)
#define VIRT_MEMORY_SIZE  SIZE_64GB
#define VIRT_MEMORY_END   (VIRT_MEMORY_START+VIRT_MEMORY_SIZE)
#define VIRT_KERNEL_START VIRT_MEMORY_END
#define VIRT_KERNEL_SIZE  SIZE_1GB
#define VIRT_KERNEL_END   (VIRT_KERNEL_START+VIRT_KERNEL_SIZE)
#elif __SIZEOF_POINTER__ == 8
#define VIRT_KERNEL_START (UINTN_MAX<<PHY_ADDR_BITS)
#define VIRT_KERNEL_SIZE  SIZE_1GB
#define VIRT_KERNEL_END   (VIRT_KERNEL_START+VIRT_KERNEL_SIZE)
/*
 * The vmalloc window sits in the level 0 slot right after the one holding the
 * kernel image, which nothing else touches. Addresses here are backed by
 * non contiguous pages populated on first touch, so they are only valid
 * through the MMU and never appear in the linear map.
 */
#define VIRT_VMALLOC_START (VIRT_KERNEL_START+SIZE_512GB)
#define VIRT_VMALLOC_SIZE  SIZE_512GB
#define VIRT_VMALLOC_END   (VIRT_VMALLOC_START+VIRT_VMALLOC_SIZE)
#define VIRT_MEMORY_START (UINTN_MAX<<(PHY_ADDR_BITS-1))
#define VIRT_MEMORY_END   (UINTN_MAX<<(PHY_ADDR_BITS-2))
#define VIRT_MEMORY_SIZE  (VIRT_MEMORY_END-VIRT_MEMORY_START)
#else
#error unsupported word size
#endif
#define KERNEL_STACK_SIZE SIZE_64KB
#define BOOT_STATUS_BAD_FDT          0xFE01
#define BOOT_STATUS_BAD_KERNEL       0xFE02
#define BOOT_STATUS_BAD_CPU          0xFE03
#define BOOT_STATUS_UNKNOWN_PRIV     0xFE04
#define BOOT_STATUS_UNKNOWN_RELOC    0xFE05
#define BOOT_STATUS_PRE_MMU_FAIL     0xFE06
#define BOOT_STATUS_POST_MMU_FAIL    0xFE07
#define BOOT_STATUS_IN_EXCEPTION     0xFE08
#define BOOT_STATUS_BAD_EXCEPTION    0xFE09
#define BOOT_STATUS_REC_EXCEPTION    0xFE0A
#define BOOT_STATUS_REC_PANIC        0xFE0B
#ifndef _ASM_FILE
extern volatile int kernel_running;
#if defined(HAVE_bool)
/* Published only after the panic CPU has finished its diagnostic output. */
extern volatile bool panic_stop;
#endif
extern void arch_early_setup(void);
extern void arch_cpu_setup(void);
extern void cpu_disable_interrupt(void);
extern void cpu_enable_interrupt(void);
extern void arch_enable_exceptions(void);
extern void arch_disable_exceptions(void);
#if defined(HAVE_cpu_context)
extern cpu_context last_crash;
#endif
#if defined(HAVE_cpu_architecture)
extern cpu_architecture cpu_arch;
#endif
#if defined(HAVE_uintn_t)
extern void arch_set_boot_status(uintn_t status);
extern uintn_t cpu_get_number(void);
extern uintn_t cpu_get_id(void);
#define HAVE_cpu_get_number
#define HAVE_cpu_get_id
#endif
#if defined(HAVE_uint64_t)
extern void sleep(uint64_t seconds);
extern void ssleep(uint64_t seconds);
extern void msleep(uint64_t milliseconds);
extern void usleep(uint64_t microseconds);
extern void nsleep(uint64_t nanoseconds);
#endif
#if defined(noreturn)
extern noreturn void cpu_freeze(void);
#if defined(cdecl_attr_printf)
extern noreturn void panic(const char*fmt,...) cdecl_attr_printf(1,2);
extern void warning(const char*fmt,...) cdecl_attr_printf(1,2);
#define PANIC_IF(_expr,_fmt...) do{\
	if(unlikely((_expr)))panic(_fmt);\
}while(0)
#define WARN_IF(_expr,_fmt...) do{\
	if(unlikely((_expr)))warning(_fmt);\
}while(0)
#define WARN_DONE(_fmt...) do{\
	warning(_fmt);\
	goto done;\
}while(0)
#define WARN_RET(r,_fmt...) do{\
	warning(_fmt);\
	return r;\
}while(0)
#define WARN_WITH(_expr,_fmt...) ({\
	bool _val=!!(_expr);\
	if(unlikely(_val))warning(_fmt);\
	unlikely(_val);\
})
#define WARN_ON(_expr) WARN_WITH(_expr,"Expression: %s failed",#_expr)
#if defined(HAVE_bool)
extern void might_sleep(void);
extern unsigned might_sleep_warning_count(void);
extern noreturn void panic_advance(int skip,bool stack,const char*fmt,...) cdecl_attr_printf(3,4);
#if defined(HAVE_va_list)
extern noreturn void vpanic(int skip,bool stack,const char*fmt,va_list va);
extern void vwarning(int skip,bool stack,const char*fmt,va_list va);
#endif
#endif
#endif
#endif
#if defined(header_func)&&defined(force_inline)&&defined(HAVE_uint64_t)
header_func force_inline int has_flag(uint64_t val,uint64_t flag){
	return (val&flag)==flag;
}
#endif
#endif
#ifdef __cplusplus
}
#endif
#endif
