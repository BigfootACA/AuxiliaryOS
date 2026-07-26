#include<defines.h>
#include<assert.h>
#include<stdint.h>
#include<stdarg.h>
#include<stdio.h>
#include<errno.h>

weak_func ssize_t printf(const char*fmt,...){
	ssize_t r;
	va_list va;
	if(unlikely(!fmt))ERET(EINVAL);
	va_start(va,fmt);
	r=vprintf(fmt,va);
	va_end(va);
	return r;
}
