#include<defines.h>
#include<assert.h>
#include<stdint.h>
#include<string.h>

size_t __strnlen_fallback(const char*s,size_t n){
	if(unlikely(!s))return 0;
	const char*p=memchr(s,0,n);
	return p?(size_t)(p-s):n;
}
