#include<errno.h>
#include<defines.h>
#include<assert.h>
#include<stdint.h>
#include<stdarg.h>
#include<stdio.h>

weak_func ssize_t asprintf(char**str,const char*fmt,...){
	ssize_t r;
	va_list va;
	if(unlikely(!str||!fmt))ERET(EINVAL);
	va_start(va,fmt);
	r=vasprintf(str,fmt,va);
	va_end(va);
	return r;
}
