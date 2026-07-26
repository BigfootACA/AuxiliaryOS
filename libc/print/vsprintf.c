#include<defines.h>
#include<assert.h>
#include<stdint.h>
#include<stdarg.h>
#include<stdio.h>
#include<stb/stb_sprintf.h>

weak_func ssize_t vsprintf(char*buf,const char*fmt,va_list va){
	return stbsp_vsprintf(buf,fmt,va);
}
