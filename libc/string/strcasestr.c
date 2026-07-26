#include<defines.h>
#include<assert.h>
#include<stdint.h>
#include<string.h>
#include<stddef.h>

char*__strcasestr_fallback(const char*h,const char*n){
	if(unlikely(!h||!n))return NULL;
	size_t l=strlen(n);
	for(;*h;h++)if(!strncasecmp(h,n,l))return (char*)h;
	return 0;
}
