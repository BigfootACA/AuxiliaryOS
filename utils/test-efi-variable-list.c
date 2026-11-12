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
efi_status efi_firmware_variable_get(const char16*n,const efi_guid*g,uint32_t*a,uintn_t*s,void*d){
 (void)n;(void)g;*a=7;if(!d){*s=2;return EFI_BUFFER_TOO_SMALL;}memset(d,0,2);*s=2;return EFI_SUCCESS;
}
efi_status efi_firmware_variable_set(const char16*n,const efi_guid*g,uint32_t a,uintn_t s,const void*d){
 (void)n;(void)g;(void)a;(void)s;(void)d;return EFI_SUCCESS;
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
int main(void){
 assert(!prepare());
 for(mode=0;mode<3;mode++){
  items=replies=position=0;
  int r=list_variables((void*)1,NULL);
  printf("mode=%u result=%d items=%u replies=%u entries=%u\n",mode,r,items,replies,position);
  if(mode==1){if(r!=-E2BIG||replies)return 1;}
  else if(r||items!=1||replies!=1)return 1;
 }
 return 0;
}
