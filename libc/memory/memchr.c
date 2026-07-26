#include<defines.h>
#include<assert.h>
#include<stdint.h>
#include<string.h>
#include<stddef.h>

void*__memchr_fallback(const void*src,int c,size_t n){
	const unsigned char*s=src;
	if(unlikely(!src))return NULL;
	c=(unsigned char)c;
	for(;n&&*s!=c;s++,n--);
	return n?(void*)s:NULL;
}
