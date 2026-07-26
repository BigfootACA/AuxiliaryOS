#include<defines.h>
#include<assert.h>
#include<stdint.h>
#include<stddef.h>
#include<string.h>

void*__memmem_fallback(const void*h,size_t hl,const void*n,size_t nl){
	char*s=(void*)h,*p=(void*)n;
	if(unlikely(!h||!n))return NULL;
	if(unlikely(nl==0))return s;
	if(unlikely(hl<nl))return NULL;
	for(;s<=(char*)h+hl-nl;s++)
		if(*s==*p&&memcmp(s+1,p+1,nl-1)==0)
			return s;
	return NULL;
}
