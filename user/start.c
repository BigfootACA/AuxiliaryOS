#include<stdlib.h>
#include<stdbool.h>
#include<syscall.h>
#include<stddef.h>
#include"libc/libc.h"

/*
 * Linux enters a new image with its arguments on SP and the rtld_fini
 * argument cleared, so keep the architecture register setup out of the C
 * startup path.
 */
#if defined(__aarch64__)
__asm__(
".text\n"
".global user_start\n"
".type user_start,@function\n"
"user_start:\n"
"\tcbnz x0, 1f\n"
"\tmov x0, sp\n"
"1:\n"
"\tb user_crt_main\n"
".size user_start,.-user_start\n"
);
#elif defined(__arm__)
__asm__(
".text\n"
".global user_start\n"
".type user_start,%function\n"
"user_start:\n"
"\tcmp r0, #0\n"
"\tmoveq r0, sp\n"
"\tb user_crt_main\n"
".size user_start,.-user_start\n"
);
#elif defined(__x86_64__)
__asm__(
".text\n"
".global user_start\n"
".type user_start,@function\n"
"user_start:\n"
"\ttest %rdi, %rdi\n"
"\tcmovz %rsp, %rdi\n"
"\tjmp user_crt_main\n"
".size user_start,.-user_start\n"
);
#elif defined(__riscv)
__asm__(
".text\n"
".globl user_start\n"
".type user_start,@function\n"
"user_start:\n"
"\tbnez a0, 1f\n"
"\tmv a0, sp\n"
"1:\n"
"\ttail user_crt_main\n"
".size user_start,.-user_start\n"
);
#endif

#if defined(__x86_64__)
__attribute__((force_align_arg_pointer))
#endif
// the frame the guard may first get its value under
__attribute__((no_stack_protector))
int user_crt_main(void*arg){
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
