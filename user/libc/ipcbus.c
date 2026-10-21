/* SPDX-License-Identifier: LGPL-3.0-or-later */
/* The IPCBUS system calls, see <sys/ipcbus.h>. */
#include<defines.h>
#include<errno.h>
#include<stddef.h>
#include<stdint.h>
#include<sys/ipcbus.h>
#include<syscall.h>

// this kernel's own numbers, the same on every architecture
#define SYS_ipcbus_create 65552
#define SYS_ipcbus_channel 65553
#define SYS_ipcbus_subscribe 65554
#define SYS_ipcbus_send 65555
#define SYS_ipcbus_method 65556
#define SYS_ipcbus_call 65557
#define SYS_ipcbus_call_async 65558
#define SYS_ipcbus_reply 65559
#define SYS_ipcbus_recv 65560
#define SYS_ipcbus_ctl 65561
#define SYS_ipcbus_property 65562
#define SYS_ipcbus_property_get 65563
#define SYS_ipcbus_property_set 65564
#define SYS_ipcbus_property_set_many 65565

static int ipcbus_sysret(intn_t value){
	if(value<0){errno=(int)-value;return -1;}
	return (int)value;
}

int ipcbus_sys_create(uint32_t flags,uint32_t pool_size){
	return ipcbus_sysret(syscall(SYS_ipcbus_create,(uintn_t)flags,(uintn_t)pool_size));
}

int ipcbus_sys_channel(int bus,const struct ipcbus_reg_args*args){
	return ipcbus_sysret(syscall(SYS_ipcbus_channel,(uintn_t)(intn_t)bus,(uintn_t)args));
}

int ipcbus_sys_subscribe(int bus,const struct ipcbus_reg_args*args){
	return ipcbus_sysret(syscall(SYS_ipcbus_subscribe,(uintn_t)(intn_t)bus,(uintn_t)args));
}

int ipcbus_sys_send(int channel,const struct ipcbus_send_args*args){
	return ipcbus_sysret(syscall(SYS_ipcbus_send,(uintn_t)(intn_t)channel,(uintn_t)args));
}

int ipcbus_sys_method(int bus,const struct ipcbus_reg_args*args){
	return ipcbus_sysret(syscall(SYS_ipcbus_method,(uintn_t)(intn_t)bus,(uintn_t)args));
}

int ipcbus_sys_call(int bus,struct ipcbus_call_args*args){
	return ipcbus_sysret(syscall(SYS_ipcbus_call,(uintn_t)(intn_t)bus,(uintn_t)args));
}

int ipcbus_sys_call_async(int bus,const struct ipcbus_call_args*args){
	return ipcbus_sysret(syscall(SYS_ipcbus_call_async,(uintn_t)(intn_t)bus,(uintn_t)args));
}

int ipcbus_sys_reply(int bus,const struct ipcbus_reply_args*args){
	return ipcbus_sysret(syscall(SYS_ipcbus_reply,(uintn_t)(intn_t)bus,(uintn_t)args));
}

int ipcbus_sys_recv(int bus,const struct ipcbus_recv_args*args){
	return ipcbus_sysret(syscall(SYS_ipcbus_recv,(uintn_t)(intn_t)bus,(uintn_t)args));
}

int ipcbus_sys_ctl(int fd,uint32_t op,void*arg){
	return ipcbus_sysret(syscall(SYS_ipcbus_ctl,(uintn_t)(intn_t)fd,(uintn_t)op,(uintn_t)arg));
}

int ipcbus_sys_property(int bus,const struct ipcbus_property_args*args){
	return ipcbus_sysret(syscall(SYS_ipcbus_property,(uintn_t)(intn_t)bus,(uintn_t)args));
}

int ipcbus_sys_property_get(int bus,struct ipcbus_prop_args*args){
	return ipcbus_sysret(syscall(SYS_ipcbus_property_get,(uintn_t)(intn_t)bus,(uintn_t)args));
}

int ipcbus_sys_property_set(int fd,struct ipcbus_prop_args*args){
	return ipcbus_sysret(syscall(SYS_ipcbus_property_set,(uintn_t)(intn_t)fd,(uintn_t)args));
}

int ipcbus_sys_property_set_many(const struct ipcbus_prop_many_args*args){
	return ipcbus_sysret(syscall(SYS_ipcbus_property_set_many,(uintn_t)args));
}
