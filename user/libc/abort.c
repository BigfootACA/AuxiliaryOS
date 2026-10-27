#include<defines.h>
#include<stdio.h>
#include<stdbool.h>

weak_func noreturn void abort(void){
	while(1);
}

weak_func void __assert_fail(const char*expr,const char*file,int line,const char*func){
	static bool in_assert=false;
	if(in_assert)abort();
	in_assert=true;
	printf("assert(%s) failed at %s@%s:%d\n",expr,file,func,line);
	abort();
}

void*__stack_chk_guard cdecl_attr_used cdecl_attr_externally_visible;
weak_func cdecl_attr_used cdecl_attr_externally_visible noreturn void __stack_chk_fail(void){
	printf("stack smashing detected\n");
	abort();
}
