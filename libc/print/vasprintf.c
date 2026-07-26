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
	if(unlikely(!str||!fmt))ERET(EINVAL);
	*str=NULL,r=vsnprintf(NULL,0,fmt,va);
	if(unlikely(r<0))return -r;
	*str=zalloc(r+2);
	if(unlikely(!str))ERET(ENOMEM);
	r=vsnprintf(*str,r+1,fmt,va);
	return r;
}
