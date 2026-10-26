/* SPDX-License-Identifier: LGPL-3.0-or-later */
#include<script-sys.h>
#include<stdarg.h>
#include<stddef.h>

extern double host_sum(int,...);
extern long double host_quad(long double);
extern int64_t host_integer(int64_t);
extern int host_callback(int(*)(int));

static double sum(int n,...){
	va_list args;double result=0;
	va_start(args,n);
	for(int i=0;i<n;i++)result+=va_arg(args,double);
	va_end(args);return result;
}
static int callback(int n){ return n+1; }

int script_main(sys_context*c){
	if(sys.version!=SYS_ABI_VERSION||sys.size!=sizeof(sys))return 1;
	if(SIZE_MAX!=(size_t)-1||UINTPTR_MAX!=(uintptr_t)-1||INTPTR_MAX<=0)return 9;
	if(sum(4,1.0,2.0,3.0,4.0)!=10.0)return 2;
	if(host_sum(10,1.0,2.0,3.0,4.0,5.0,6.0,7.0,8.0,9.0,10.0)!=55.0)return 3;
	if(host_integer(-9223372036854775807LL)!=-9223372036854775807LL)return 4;
	if(host_callback(callback)!=92)return 5;
	volatile long double a=0x1p100L,b=2.0L;
	if((a*b)/a!=2.0L||host_quad(a)!=a*b)return 6;
	volatile char*p=alloca(96);p[0]=17;p[95]=23;
	if(p[0]+p[95]!=40)return 7;
	sys_value*out=0;
	if(sys.call(c,"compiler-test",0,0,&out)||out!=(sys_value*)c)return 8;
	return 0;
}
