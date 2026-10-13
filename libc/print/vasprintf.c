#include<defines.h>
#include<assert.h>
#include<stdint.h>
#include<string.h>
#include<stdarg.h>
#include<stdlib.h>
#include<stddef.h>
#include<stdio.h>
#include<errno.h>

weak_func ssize_t vasprintf(char**str,const char*fmt,va_list va){
	ssize_t r;
	va_list copy;
	if(unlikely(!str||!fmt))ERET(EINVAL);
	*str=NULL;
	va_copy(copy,va);
	r=vsnprintf(NULL,0,fmt,copy);
	va_end(copy);
	if(unlikely(r<0))return -r;
	*str=zalloc(r+2);
	if(unlikely(!*str))ERET(ENOMEM);
	va_copy(copy,va);
	r=vsnprintf(*str,r+1,fmt,copy);
	va_end(copy);
	return r;
}
