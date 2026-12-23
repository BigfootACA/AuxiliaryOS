/* SPDX-License-Identifier: LGPL-3.0-or-later */
#ifndef UEFI_MEMORY_TEST_STUBS_H
#define UEFI_MEMORY_TEST_STUBS_H
#include<stdint.h>
#include<stddef.h>
#include<stdbool.h>
#include<stdlib.h>
#include<stdio.h>
#include<string.h>
#include<errno.h>
#include<assert.h>
#include<stdarg.h>
#include<setjmp.h>
#include<libfdt.h>
#include<defines.h>
#ifndef HAVE_uintn_t
typedef uintptr_t uintn_t;
#define HAVE_uintn_t
#endif
#ifndef UINTN_MAX
#define UINTN_MAX UINTPTR_MAX
#endif
#define HAVE_uintn_t
#define HAVE_uint32_t
#define HAVE_uint64_t
#define HAVE_uint8_t
#define HAVE_int32_t
#define HAVE_size_t
#define HAVE_bool
#define PAGE_SIZE_BITS 12
#define PHY_ADDR_BITS 48
#define VIRT_MEMORY_SIZE UINT64_MAX
#ifndef SIZE_2MB
#define SIZE_2MB (2U*1024*1024)
#endif
#define memzero(p,n) memset(p,0,n)
#define FMT_H64 "llx"
#ifndef FMT_HN
#define FMT_HN "lx"
#endif
#ifndef FMT_UN
#define FMT_UN "lu"
#endif
#define FMT_U64 "llu"
#define FMT_S "zu"
#define strerr strerror(errno)
#define zalloc(n) calloc(1,n)
#define _KERNEL_H
#define _KERNEL_LOG_H
#define _KERNEL_SPINLOCK_H
#define _KERNEL_SYNC_H
#define _KERNEL_DRIVER_H
#define _KERNEL_SECTIONS_H
#define _KERNEL_PAGE_H
#define KERNEL_MM_INVENTORY_H
#define KERNEL_MM_INVENTORY_CAPTURE_H
#define _KERNEL_INITDATA_H
#define INITDATA_MM_MAP_RESERVER 0x10000014
#define INITDATA_MM_BOOT_MEMORY_SOURCE 0x10000042
#define INITDATA_CPIO_VARIANT 0x1000002A
#define EFI_WRAPPER_EFI_STRING_H
#define _READABLE_H
#define _LIST_H
#include<efi/efi_spec.h>
#include<kernel/core/fdt.h>
#include<kernel/fs/fs-config.h>
#include<kernel/mm/memory.h>
#include<kernel/firmware/efi-rt.h>
weak_func void fs_config_apply(const char*path,uid_t*uid,gid_t*gid,mode_t*mode){
	(void)path;(void)uid;(void)gid;(void)mode;
}
int log_trace_errno(int r,const char*f,int l,const char*fn){
	(void)f;(void)l;(void)fn;return r;
}
static inline void test_log(const char*fmt,...){(void)fmt;}
static unsigned uefi_duplicate_debug;
static inline void test_debug(const char*fmt,...){
	if(strstr(fmt,"duplicate UEFI physical range"))uefi_duplicate_debug++;
}
#define log_verbose test_log
#define log_verb test_log
#define log_debug test_debug
#define log_info test_log
#define log_warn test_log
#define log_error test_log
static inline void log_printf(int level,const char*fmt,...){(void)level;(void)fmt;}
#define LOG_WARNING 1
#define LOG_DEBUG 0
#define LOG_PREFIX ""
static inline bool test_warn(bool condition){return condition;}
#define WARN_ON(v) test_warn(v)
#define has_flag(v,f) (((v)&(f))==(f))
#define readable_int(b,n) ((void)(n),(b)[0]=0,(b))
#define efi_memory_type_to_string(t) ((void)(t),"memory")
extern noreturn void panic(const char*fmt,...);
#define PANIC_IF(v,...) do{if(v)panic(__VA_ARGS__);}while(0)
typedef int spinlock;
typedef int mutex;
#define spinlock_initiator 0
#define mutex_initiator(n) 0
#define spinlock_lock(p) ((void)(p))
#define spinlock_unlock(p) ((void)(p))
#define mutex_lock_uninterruptible(p) ((void)(p))
#define mutex_unlock(p) ((void)(p))
#define spinlock_lock_func(n,t,args,call,...) t n args{return n##_locked call;}
#define REGISTER_MM_INVENTORY_LOCK(n,p)
typedef int(*mm_map_reserver)(const memory_map*);
struct test_initdata_value{
	union{
		void*value;
		mm_map_reserver map_reserver;
	};
};
struct test_initdata{struct test_initdata_value*data;};
static struct test_initdata_value test_reserver;
#define FOREACH_INITDATA(t,n) \
	for(struct test_initdata n={ \
		((t)==INITDATA_MM_MAP_RESERVER&&test_reserver.value)?&test_reserver:NULL}; \
		n.data;n.data=NULL)
static inline void mm_inventory_write_begin(void){}
static inline void mm_inventory_write_end(void){}
/*
 * The host probe bypasses driver.h and page.h because they pull in
 * kernel-only driver, sysfs, of and page allocator dependencies. Keep the
 * layouts and prototypes used by included mm sources in sync with those
 * headers instead.
 */
typedef struct device_mem{struct device_mem*next;uint64_t base,real,length;uint32_t flags;void*mapping;}device_mem;
typedef struct driver{struct{bool write_combine;}features;}driver;
typedef struct device{driver*driver;char id[40];device_mem*res;spinlock lock;
	struct{fdt*fdt;int node;}of;
}device;
typedef struct list_ext{void*data;}list_ext;
static list_ext*drv_devices;
static inline list_ext*list_first_ext(list_ext*p){(void)p;return NULL;}
static inline list_ext*list_next_ext(list_ext*p){(void)p;return NULL;}
#define LIST_DATA_DECLARE(n,p,t) t n=(p)->data
extern void*fdt_phy_address,*fdt_virt_address,*image_phy_start;
#define fdt_address fdt_virt_address
extern uint8_t kernel_start[],kernel_end[],setupheap_start[],setupheap_end[];
extern void mm_early_reset(void);
extern uintn_t mm_early_try_reserve_phys(const char*name,size_t size,size_t align);
#endif
