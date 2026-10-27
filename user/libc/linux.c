#include<stdlib.h>
#include<stdint.h>
#include<syscall.h>

#if defined(__x86_64__)
#define LINUX_SYS_WRITE 1
#define LINUX_SYS_EXIT 60
#elif __SIZEOF_POINTER__==4
#define LINUX_SYS_WRITE 4
#define LINUX_SYS_EXIT 1
#else
#define LINUX_SYS_WRITE 64
#define LINUX_SYS_EXIT 93
#endif

static noreturn void bye_linux(void){
	const char*str="This program can not running under Linux\n";
	syscall(LINUX_SYS_WRITE,2,(uintptr_t)str,41);
	syscall(LINUX_SYS_EXIT,255);
	abort();
}

void check_linux(void){
	if(is_linux())
		bye_linux();
}
