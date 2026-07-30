#include<errno.h>
#include<defines.h>
#include<assert.h>
#include<stdint.h>
#include<string.h>
#include<stddef.h>
#include<stdlib.h>

weak_func char*strndup(const char*str,size_t max){
	if(unlikely(!str))EPRET(EINVAL);
	size_t len=strnlen(str,max);
	char*dup=malloc(len+1);
	if(unlikely(!dup))EPRET(ENOMEM);
	memcpy(dup,str,len);
	dup[len]=0;
	return dup;
}
