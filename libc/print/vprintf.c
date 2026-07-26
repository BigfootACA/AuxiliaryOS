#include<defines.h>
#include<assert.h>
#include<stdint.h>
#include<stdarg.h>
#include<stddef.h>
#include<stdlib.h>
#include<stdio.h>

weak_func ssize_t vprintf(const char*fmt,va_list va){
	ssize_t r;
	char*buff=NULL;
	r=vasprintf(&buff,fmt,va);
	if(likely(r>0))put(buff);
	if(buff)free(buff);
	return r;
}
