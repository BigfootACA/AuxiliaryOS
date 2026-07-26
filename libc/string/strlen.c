#include<defines.h>
#include<assert.h>
#include<stdint.h>
#include<string.h>

size_t __strlen_fallback(const char*s){
	const char*a=s;
	if(unlikely(!s))return 0;
	for(;*s;s++);
	return s-a;
}
