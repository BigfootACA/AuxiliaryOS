#include<stdlib.h>
#include<stdint.h>
#include<syscall.h>

static noreturn void bye_linux(void){
	const char*str="This program can not running under Linux\n";
	syscall(64,2,(uintptr_t)str,41);
	syscall(93,255);
	abort();
}

void check_linux(void){
	if(is_linux())
		bye_linux();
}
