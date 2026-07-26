#include<defines.h>
#include<assert.h>
#include<stdint.h>
#include<stddef.h>
#include<string.h>

char*__strstr_fallback(const char*h,const char*n){
	if(unlikely(!h||!n||!*n))return (char*)h;
	size_t hl=strlen(h),nl=strlen(n);
	return memmem(h,hl,n,nl);
}