#include<defines.h>
#include<assert.h>
#include<stdint.h>
#include<stdarg.h>
#include<stdio.h>
#include<errno.h>
#include<stb/stb_sprintf.h>

weak_func ssize_t vsnprintf(char*buf,size_t count,const char*fmt,va_list va){
	if(unlikely(!fmt))ERET(EINVAL);
	if(unlikely((!buf&&count>0)))ERET(EINVAL);
	ssize_t r=stbsp_vsnprintf(buf,count,fmt,va);
	return r;
}
