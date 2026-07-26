#include<defines.h>
#include<assert.h>
#include<stdint.h>
#include<string.h>
#include<stddef.h>

void*__memmove_fallback(void*dest,const void*src,size_t n){
	char*d=dest;
	const char*s=src;
	if(unlikely(!dest||!src))return NULL;
	if(unlikely(d==s))return d;
	if((uintptr_t)s-(uintptr_t)d-n<=-2*n)
		return memcpy(d,s,n);
	if(d<s){
		for(;n;n--)*d++=*s++;
	}else{
		while(n)n--,d[n]=s[n];
	}
	return dest;
}
