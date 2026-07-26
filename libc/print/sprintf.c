#include<defines.h>
#include<assert.h>
#include<stdint.h>
#include<stdarg.h>
#include<stdio.h>
#include<errno.h>

weak_func ssize_t sprintf(char*buf,const char*fmt,...){
	int r;
	va_list va;
	if(unlikely(!fmt))ERET(EINVAL);
	va_start(va,fmt);
	r=vsprintf(buf,fmt,va);
	va_end(va);
	return r;
}
