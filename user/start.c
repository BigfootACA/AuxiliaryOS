#include<stdlib.h>
#include<stdbool.h>
#include<syscall.h>
#include<stddef.h>
#include"libc/libc.h"

#if defined(__x86_64__)
__attribute__((force_align_arg_pointer))
#endif
int user_crt_start(void*arg){
	int ret;
	uintn_t*stack=arg;
	int argc=stack?(int)stack[0]:0;
	char**argv=stack?(char**)&stack[1]:NULL;
	char**envp=argv?argv+argc+1:NULL;
	extern char**environ;
	environ=envp;
	user_libc_start_initialize(arg);
	ret=main(argc,argv);
	user_libc_start_finialize(arg);
	exit(ret);
	return ret;
}
