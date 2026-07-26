#include<defines.h>
#include<assert.h>
#include<stdint.h>
#include<stdarg.h>
#include<stdio.h>
#include<errno.h>

weak_func ssize_t snprintf(char*buf,size_t count,const char*fmt,...){
	ssize_t r;
	va_list va;
	if(unlikely(!fmt))ERET(EINVAL);
	if(unlikely((!buf&&count>0)))ERET(EINVAL);
	va_start(va,fmt);
	r=vsnprintf(buf,count,fmt,va);
	va_end(va);
	return r;
}
