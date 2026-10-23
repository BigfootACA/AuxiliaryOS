#include<defines.h>
#include<assert.h>
#include<stdint.h>
#include<string.h>
#include<stddef.h>

char*__stpncpy_fallback(char*d,const char*s,size_t n){
	if(unlikely(!d||!s))return NULL;
	size_t len=strnlen(s,n);
	memcpy(d,s,len);
	memzero(d+len,n-len);
	return d+len;
}
