#include<stddef.h>
#include"libc.h"

char**environ=NULL;

int user_libc_start_initialize(void*arg){
	(void)arg;
	check_linux();
	return 0;
}

int user_libc_start_finialize(void*arg){
	(void)arg;
	return 0;
}
