#include<defines.h>
#include<assert.h>
#include<stdint.h>
#include<string.h>
#include<stddef.h>

void*__mempcpy_fallback(void*dest,const void*src,size_t n){
	if(unlikely(!dest||!src))return NULL;
	return (char*)memcpy(dest,src,n)+n;
}
