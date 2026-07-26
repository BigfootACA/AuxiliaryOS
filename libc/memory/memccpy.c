#include<defines.h>
#include<assert.h>
#include<stdint.h>
#include<string.h>
#include<stddef.h>

void*__memccpy_fallback(void*dest,const void*src,int c,size_t n){
	unsigned char*d=dest;
	const unsigned char*s=src;
	if(unlikely(!dest||!src))return NULL;
	c=(unsigned char)c;
	for(;n&&(*d=*s)!=c;n--,s++,d++);
	return n?d+1:NULL;
}
