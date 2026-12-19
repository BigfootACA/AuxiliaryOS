/* SPDX-License-Identifier: LGPL-3.0-or-later */
#include<stdint.h>
#include<stdlib.h>
#include<stdio.h>
#include<assert.h>
typedef uintptr_t uintn_t;
#include<efi/efi_spec.h>
#include"efi-variable-test-stubs.h"
ipcbus_view fields[4];
#define _KERNEL_IPC_IPCBUS_H
#define _KERNEL_SYNC_H
#define _KERNEL_LOG_H
#define log_info(...) ((void)0)
typedef int mutex;
#define mutex_initiator(name) 0
#define mutex_lock_uninterruptible(lock) ((void)(lock))
#define mutex_unlock(lock) ((void)(lock))
typedef int ipcbus_kmethod;
typedef int ipcbus_kcall;
typedef int(*ipcbus_kmethod_fn)(ipcbus_kcall*,void*);
static unsigned items,replies,position,mode;
static ipcbus_view ipcbus_kcall_request(ipcbus_kcall*c){(void)c;return (ipcbus_view){0};}
static int ipcbus_kcall_reply(ipcbus_kcall*c,const void*p,size_t n){(void)c;(void)p;(void)n;replies++;return 0;}
static int ipcbus_writer_finish(ipcbus_writer*w,const void**p,size_t*n){(void)w;*p=NULL;*n=0;return 0;}
static int ipcbus_kmethod_create_service(const char*p,const char*n,const char*s,ipcbus_kmethod_fn f,void*v,ipcbus_kmethod**out){
 (void)p;(void)n;(void)s;(void)f;(void)v;*out=(void*)1;return 0;
}
static void ipcbus_kmethod_destroy(ipcbus_kmethod*m){(void)m;}
#define REGISTER_IPCBUS_NAMESPACE(n,p,f)
#undef ipcbus_write_string
#define ipcbus_write_string(w,n) ((void)(w),(void)(n),items++)
#ifndef VARIABLE_SOURCE
#define VARIABLE_SOURCE "../kernel/uefi/runtime/variables.c"
#endif
#include VARIABLE_SOURCE
static const uint8_t global[16]={0x61,0xdf,0xe4,0x8b,0xca,0x93,0xd2,0x11,0xaa,0x0d,0,0xe0,0x98,3,0x2b,0x8c};
static int get_mode;
static const char*get_name;
static uint32_t get_attrs;
static const void*get_data;
static size_t get_size;
static bool set_called;
static uint32_t set_attrs;
static size_t set_size;
static uint8_t set_data[EFI_BOOT_DATA_MAX];
static bool wide_name_is(const char16*wide,const char*name){
 size_t length=strlen(name);
 for(size_t i=0;i<length;i++)if(wide[i]!=(char16)(uint8_t)name[i])return false;
 return !wide[length];
}
efi_status efi_firmware_variable_get(const char16*n,const efi_guid*g,uint32_t*a,uintn_t*s,void*d){
 if(get_mode==2)return EFI_NOT_FOUND;
 if(get_mode==1){
  if(!wide_name_is(n,get_name)||memcmp(g,global,sizeof(global)))return EFI_NOT_FOUND;
  *a=get_attrs;
  if(!d||*s<get_size){*s=get_size;return EFI_BUFFER_TOO_SMALL;}
  if(get_size)memcpy(d,get_data,get_size);
  *s=get_size;return EFI_SUCCESS;
 }
 (void)n;(void)g;*a=7;if(!d){*s=2;return EFI_BUFFER_TOO_SMALL;}memset(d,0,2);*s=2;return EFI_SUCCESS;
}
efi_status efi_firmware_variable_set(const char16*n,const efi_guid*g,uint32_t a,uintn_t s,const void*d){
 (void)n;(void)g;set_called=true;set_attrs=a;set_size=s;
 if(s<=sizeof(set_data)&&d)memcpy(set_data,d,s);
 return EFI_SUCCESS;
}
efi_status efi_firmware_variable_next(uintn_t*s,char16*n,efi_guid*g){
 const char*name=mode==1?"BootOrder":"BootCurrent";
 if((mode==0||mode==2)&&position>(mode==2?1U:0U))return EFI_NOT_FOUND;
 if(mode==2&&position==0){
  if(*s<602){*s=602;return EFI_BUFFER_TOO_SMALL;}
  for(unsigned i=0;i<300;i++)n[i]='x';n[300]=0;*s=602;
 }else{
  if(mode==1&&position)name="Unknown";
  size_t length=strlen(name);assert(*s>=(length+1)*2);
  for(unsigned i=0;i<=length;i++)n[i]=name[i];*s=(length+1)*2;
 }
 memcpy(g,global,16);position++;return EFI_SUCCESS;
}
static void set_fields(const char*name,uint32_t attrs,const void*data,size_t size){
 fields[0]=(ipcbus_view){.type=IPCBUS_TYPE_STRING,.data=name,.length=strlen(name)};
 fields[1]=(ipcbus_view){.type=IPCBUS_TYPE_BLOB,.data=global,.length=sizeof(global)};
 fields[2]=(ipcbus_view){.type=IPCBUS_TYPE_INT,.integer=attrs};
 fields[3]=(ipcbus_view){.type=data?IPCBUS_TYPE_BLOB:IPCBUS_TYPE_NULL,.data=data,.length=size};
}
static int append_case(const char*label,const char*name,uint32_t attrs,
 const void*data,size_t size,int want,const void*merged,size_t merged_size){
 set_fields(name,attrs,data,size);
 set_called=false;set_attrs=0;set_size=0;memset(set_data,0,sizeof(set_data));
 int r=set_variable(NULL,NULL);
 bool ok=r==want&&set_called==(want==0);
 if(ok&&!want)
  ok=set_attrs==(attrs&~EFI_VARIABLE_APPEND_WRITE)&&set_size==merged_size&&
     (!merged_size||!memcmp(set_data,merged,merged_size));
 if(!ok)printf("append %s: result %d called %u attrs %#x size %zu\n",
  label,r,set_called,set_attrs,set_size);
 else printf("append %s: passed\n",label);
 return ok?0:1;
}
static int append_tests(void){
 static const uint8_t option[]={1,0,0,0,4,0,0,0,0x7f,0xff,4,0};
 static const uint8_t optional[]={1,0,0,0,4,0,0,0,0x7f,0xff,4,0,0x6d};
 static const uint8_t truncated[]={1,0,0,0};
 static const uint8_t malformed[]={1,0,0,0,4,0,0,0,0x7f,0xfe,4,0};
 static const uint8_t order[]={0,0};
 static const uint8_t order_append[]={1,0};
 static const uint8_t order_merged[]={0,0,1,0};
 static const uint8_t boot_next[]={0,0};
 static const uint8_t boot_next_append[]={1,0};
 int failed=0;
 get_mode=1;get_name="BootF1A7";get_attrs=7;get_data=option;get_size=sizeof(option);
 failed+=append_case("boot option optional data","BootF1A7",7|EFI_VARIABLE_APPEND_WRITE,
  &optional[sizeof(option)],1,0,optional,sizeof(optional));
 get_mode=1;get_name="BootOrder";get_attrs=7;get_data=order;get_size=sizeof(order);
 failed+=append_case("boot order entry","BootOrder",7|EFI_VARIABLE_APPEND_WRITE,
  order_append,sizeof(order_append),0,order_merged,sizeof(order_merged));
 failed+=append_case("odd boot order","BootOrder",7|EFI_VARIABLE_APPEND_WRITE,
  &order_append[0],1,-EINVAL,NULL,0);
 get_mode=2;
 failed+=append_case("new boot next","BootNext",7|EFI_VARIABLE_APPEND_WRITE,
  boot_next,sizeof(boot_next),0,boot_next,sizeof(boot_next));
 failed+=append_case("truncated boot option","BootF1A7",7|EFI_VARIABLE_APPEND_WRITE,
  truncated,sizeof(truncated),-EINVAL,NULL,0);
 failed+=append_case("malformed boot option","BootF1A7",7|EFI_VARIABLE_APPEND_WRITE,
  malformed,sizeof(malformed),-EINVAL,NULL,0);
 failed+=append_case("truncated driver option","Driver0001",7|EFI_VARIABLE_APPEND_WRITE,
  truncated,sizeof(truncated),-EINVAL,NULL,0);
 get_mode=1;get_name="BootNext";get_attrs=7;get_data=boot_next;get_size=sizeof(boot_next);
 failed+=append_case("boot next overflow","BootNext",7|EFI_VARIABLE_APPEND_WRITE,
  boot_next_append,sizeof(boot_next_append),-EINVAL,NULL,0);
 return failed;
}
int main(void){
 assert(!prepare());
 for(mode=0;mode<3;mode++){
  items=replies=position=0;
  int r=list_variables((void*)1,NULL);
  printf("mode=%u result=%d items=%u replies=%u entries=%u\n",mode,r,items,replies,position);
  if(mode==1){if(r!=-E2BIG||replies)return 1;}
  else if(r||items!=1||replies!=1)return 1;
 }
 if(append_tests())return 1;
 return 0;
}
