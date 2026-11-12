/* SPDX-License-Identifier: LGPL-3.0-or-later */
#include<stdint.h>
#include<stdlib.h>
#include<stdio.h>
#include<assert.h>
#include<pthread.h>
#include<stdatomic.h>
#include<unistd.h>
#include<errno.h>
typedef uintptr_t uintn_t;
#include<efi/efi_spec.h>
#define _KERNEL_EFI_RT_H
#define _KERNEL_MEMORY_H
#define _KERNEL_IRQ_H
#define _KERNEL_SYNC_H
#ifndef __aarch64__
#define __aarch64__
#endif
typedef pthread_mutex_t mutex;
#define mutex_initiator(name) PTHREAD_MUTEX_INITIALIZER
#define mutex_lock_uninterruptible(lock) pthread_mutex_lock(lock)
#define mutex_unlock(lock) pthread_mutex_unlock(lock)
static struct{efi_runtime_services*rt;int map;}efi_rt;
#define FOREACH_MAP(d,m) for((void)(m),(d)=NULL;(d);)
typedef int mmu_table;
typedef struct{unsigned num;struct{bool writable,executable;}bits;}memory_map_flags;
enum{MEM_FLAG_RWX,MEM_MMIO,MEM_KERNEL};
#undef PAGE_SIZE
#define PAGE_SIZE 4096
static mmu_table*mmu_alloc_tbl(void){return calloc(1,sizeof(mmu_table));}
static void mmu_free_tbl_rec(mmu_table*t,int i){(void)i;free(t);}
static int mmu_map_virt_to_phy(mmu_table*t,uintn_t a,uintn_t b,uintn_t c,int d,memory_map_flags f){
 (void)t;(void)a;(void)b;(void)c;(void)d;(void)f;return 0;
}
#define mm_virt_to_phys(x) (x)
typedef struct{uint64_t value,BADDR;}ttbr_data;
typedef struct{struct{struct{bool EPD0;}l;}r;}tcr_data;
static ttbr_data arm_read_ttbr0_el1(void){return (ttbr_data){0};}
static tcr_data arm_read_tcr_el1(void){return (tcr_data){0};}
static void arm_write_ttbr0_el1(ttbr_data d){(void)d;}
static void arm_write_tcr_el1(tcr_data d){(void)d;}
static void arm_inv_tlb_el1(void){}
static uintn_t irq_save(void){return 0;}
static void irq_restore(uintn_t f){(void)f;}
#include"../kernel/uefi/runtime/variable-call.c"

static atomic_uint inside,collisions,calls;
static void enter(void){if(atomic_fetch_add(&inside,1))collisions++;usleep(100);calls++;}
static void leave(void){atomic_fetch_sub(&inside,1);}
static efi_status efiapi get(const char16*n,const efi_guid*g,uint32_t*a,uintn_t*s,void*d){
 (void)n;(void)g;(void)a;enter();if(d&&*s>=4)memset(d,0,4);leave();return EFI_SUCCESS;
}
static efi_status efiapi set(const char16*n,const efi_guid*g,uint32_t a,uintn_t s,void*d){
 (void)n;(void)g;(void)a;(void)s;(void)d;enter();leave();return EFI_SUCCESS;
}
static efi_status efiapi next(uintn_t*s,char16*n,const efi_guid*g){(void)s;(void)n;(void)g;enter();leave();return EFI_NOT_FOUND;}
typedef struct{struct{uint32_t offset_gps;}rtc_info;uint32_t offset;}pm8xxx_rtc;
static const char16 qcom_uefi_rtc_name[]=L"RTCInfo";
static const efi_guid qcom_uefi_rtc_guid={0};
#define RTC_TIMESTAMP_EPOCH_GPS 0
static int pm8xxx_efi_errno(efi_status s){return s==EFI_SUCCESS?0:1;}
/* The two unchanged production function bodies are copied by the runner. */
#include<rtc-functions.inc>
static void*rtc_thread(void*p){
 (void)p;pm8xxx_rtc rtc={0};
 for(unsigned i=0;i<100;i++){assert(!pm8xxx_read_uefi_offset(&rtc));assert(!pm8xxx_write_uefi_offset(&rtc,1));}
 return NULL;
}
static void*variable_thread(void*p){
 (void)p;uint32_t attrs=7,data=0;uintn_t size=4;char16 name[2]={0};efi_guid guid={0};
 for(unsigned i=0;i<100;i++){
  assert(efi_firmware_variable_get(name,&guid,&attrs,&size,&data)==EFI_SUCCESS);
  assert(efi_firmware_variable_set(name,&guid,attrs,size,&data)==EFI_SUCCESS);
  assert(efi_firmware_variable_next(&size,name,&guid)==EFI_NOT_FOUND);
 }
 return NULL;
}
int main(void){
 efi_runtime_services rt={.get_var=get,.set_var=set,.get_next_var_name=next};efi_rt.rt=&rt;
 pthread_t rtc,variable;assert(!pthread_create(&rtc,NULL,rtc_thread,NULL));assert(!pthread_create(&variable,NULL,variable_thread,NULL));
 pthread_join(rtc,NULL);pthread_join(variable,NULL);
 printf("native runtime RTC/variables concurrency: %u calls, %u overlaps\n",calls,collisions);
 return collisions?1:0;
}
