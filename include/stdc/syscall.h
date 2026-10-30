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
extern intn_t syscall(intn_t no,...);
header_func int is_linux(void){
	/* ipcbus_ctl is native only; Linux has no such number and says ENOSYS. */
	return syscall(65561,0,0,0,0,0,0)==-ENOSYS;
}
#endif
#ifdef __cplusplus
}
#endif
#endif
