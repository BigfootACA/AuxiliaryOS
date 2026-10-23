#include<defines.h>
#include<assert.h>
#include<stdint.h>
#include<stddef.h>
#include<string.h>

void*__memmem_fallback(const void*h,size_t hl,const void*n,size_t nl){
	const char*s=h,*p=n,*last;
	if(unlikely(!h||!n))return NULL;
	if(unlikely(nl==0))return (void*)s;
	if(unlikely(hl<nl))return NULL;
	// memchr finds each place the needle could start; only those are compared
	for(last=s+hl-nl;s<=last;s++){
		if(!(s=memchr(s,*p,(size_t)(last-s)+1)))return NULL;
		if(memcmp(s+1,p+1,nl-1)==0)return (void*)s;
	}
	return NULL;
}
