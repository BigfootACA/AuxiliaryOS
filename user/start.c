#include<stdlib.h>
#include<stdbool.h>
#include<syscall.h>
#include<stddef.h>
#include"libc/libc.h"

int user_crt_start(void*arg){
	int ret;
	user_libc_start_initialize(arg);
	ret=main(1,(char*[]){"user",NULL});
	user_libc_start_finialize(arg);
	exit(ret);
	return ret;
}
