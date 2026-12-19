#ifndef _KERNEL_DEBUGGING_H
#define _KERNEL_DEBUGGING_H
#define STACK_BACKTRACE_MAX 64
#ifdef __cplusplus
extern "C"{
#endif
typedef struct ksym ksym;
typedef struct ksym_head ksym_head;
typedef struct kern_symbol kern_symbol;
#if defined(HAVE_uint64_t)&&defined(HAVE_uint32_t)&&defined(HAVE_uint16_t)&&defined(HAVE_uint8_t)
struct ksym{
	uint8_t bind:8;
	uint8_t type:8;
	uint32_t name:24;
	uint32_t size:24;
	uint64_t addr:64;
}__attribute__((packed));
struct ksym_head{
	char magic[4];
	uint32_t str_off;
	uint32_t count;
	uint32_t crc32;
	ksym symbols[0];
};
struct kern_symbol{
	char name[228];
	uint16_t bind;
	uint16_t type;
	uint64_t sym_addr;
	uint64_t req_addr;
	uint32_t sym_size;
	uint32_t req_off;
};
#define HAVE_ksym
#define HAVE_kern_symbol
#endif
#if defined(HAVE_bool)&&defined(HAVE_uintn_t)
extern bool lookup_symbol_mem(uintn_t addr,kern_symbol*sym);
extern bool lookup_symbol_off(uintn_t addr,kern_symbol*sym);
#if defined(HAVE_mode_t)
extern bool valid_address(uintn_t addr,size_t len,mode_t mode);
extern bool platform_valid_address(uintn_t addr,size_t len,mode_t mode);
#endif
#endif
#if defined(HAVE_uintn_t)
#if defined(HAVE_size_t)
extern int stack_backtrace(int skip,uintn_t*buffer,size_t size);
extern void address_stringify(uintn_t addr,char*buff,size_t len);
#endif
extern uintn_t*stack_backtrace_alloc(int skip,int*cnt);
#endif
#if defined(HAVE_log_level)
#if defined(HAVE_uintn_t)
extern void stack_backtrace_print_from(log_level level,uintn_t*backtrace,int cnt);
#endif
extern void stack_backtrace_print(log_level level,int skip);
#endif
#if defined(HAVE_cpu_context)
#if defined(HAVE_uintn_t)
extern int stack_backtrace_context(cpu_context*ctx,int skip,uintn_t*buffer,size_t size);
extern uintn_t*stack_backtrace_context_alloc(cpu_context*ctx,int skip,int*cnt);
#endif
#if defined(HAVE_log_level)
extern void stack_backtrace_context_print(log_level level,cpu_context*ctx,int skip);
#if defined(__aarch64__)
extern void arm64_exception_backtrace(log_level level,cpu_context*ctx);
extern bool arm64_report_user_fault(cpu_context*ctx);
#endif
#endif
#endif
#ifdef __cplusplus
}
#endif
#endif
