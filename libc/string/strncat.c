#include<defines.h>
#include<assert.h>
#include<stdint.h>
#include<stddef.h>
#include<string.h>

char*__strncat_fallback(char*d,const char*s,size_t n){
	if(unlikely(!d||!s))return NULL;
	char*end=d+strlen(d);
	size_t len=strnlen(s,n);
	memcpy(end,s,len);
	end[len]=0;
	return d;
}
