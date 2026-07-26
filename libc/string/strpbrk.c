#include<defines.h>
#include<assert.h>
#include<stdint.h>
#include<stddef.h>
#include<string.h>
#include<errno.h>

char*__strpbrk_fallback(const char*s,const char*b){
	if(unlikely(!s))EPRET(EINVAL);
	s+=strcspn(s,b);
	return *s?(char*)s:0;
}
