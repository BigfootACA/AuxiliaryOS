/* POSIX wrappers for Linux priority and resource-usage system calls. */

#include<defines.h>
#include<stdint.h>
#include<stddef.h>
#include<errno.h>
#include<syscall.h>
#include<sys/resource.h>

#if defined(__x86_64__)
#define SYS_setpriority 141
#define SYS_getpriority 140
#define SYS_getrusage 98
#else
#define SYS_setpriority 140
#define SYS_getpriority 141
#define SYS_getrusage 165
#endif

int getpriority(int which,id_t who){
	intn_t result=syscall(
		SYS_getpriority,(uintn_t)(intn_t)which,(uintn_t)who,0,0,0,0
	);
	if(result<0){errno=(int)-result;return -1;}
	errno=0;
	return 20-(int)result;
}

int setpriority(int which,id_t who,int value){
	intn_t result=syscall(
		SYS_setpriority,(uintn_t)(intn_t)which,(uintn_t)who,
		(uintn_t)(intn_t)value,0,0,0
	);
	if(result<0){errno=(int)-result;return -1;}
	errno=0;
	return 0;
}

int getrusage(int who,struct rusage*usage){
	intn_t result=syscall(
		SYS_getrusage,(uintn_t)(intn_t)who,(uintn_t)usage,0,0,0,0
	);
	if(result<0){errno=(int)-result;return -1;}
	errno=0;
	return 0;
}
