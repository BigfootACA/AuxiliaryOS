#include<defines.h>
#include<assert.h>
#include<stdint.h>
#include<string.h>
#include<stddef.h>

void*__memccpy_fallback(void*dest,const void*src,int c,size_t n){
	const unsigned char*stop;
	if(unlikely(!dest||!src))return NULL;
	// copy up to and including the first c, or all n bytes when there is none
	if(!(stop=memchr(src,c,n))){
		memcpy(dest,src,n);
		return NULL;
	}
	n=(size_t)(stop-(const unsigned char*)src)+1;
	memcpy(dest,src,n);
	return (unsigned char*)dest+n;
}
