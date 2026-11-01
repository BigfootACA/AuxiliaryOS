#ifndef _SYSCALL_H
#define _SYSCALL_H
#ifdef __cplusplus
extern "C"{
#endif
#ifdef USER
#include<assert.h>
#include<defines.h>
#include<stdint.h>
#include<errno.h>
#if defined(__x86_64__)
#include<string.h>
#include<sys/utsname.h>
#endif
extern intn_t syscall(intn_t no,...);
header_func int is_linux(void){
#if defined(__x86_64__)
	/* x86_64 exposes only the Linux ABI, so probe the native identity. */
	struct utsname info;
	return uname(&info)<0||strcmp(info.sysname,"AuxiliaryOS")!=0;
#else
	/* ipcbus_ctl is native only; Linux has no such number and says ENOSYS. */
	return syscall(65561,0,0,0,0,0,0)==-ENOSYS;
#endif
}
#endif
#ifdef __cplusplus
}
#endif
#endif
